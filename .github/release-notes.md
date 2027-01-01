DKB Recomp 0.7.4: a static recompilation of *Donkey Kong Bananza* (Switch 2) to a native Windows exe with a Vulkan renderer. It is still experimental (0.x). This is a patch release on top of 0.7.3: no more drops to 30 fps when a single frame is late, shorter stops on a first visit, several crashes and a loss of sound fixed, long stalls on older processors gone, RenHDrum 0.9.1, DualSense triggers that follow what DK does, more HUD options, stereoscopic 3D, and mods that bring their own code.

**The packages hold no game data, and no release ever will.** You build the game on your own PC from your own dump of **1.0.0 or the 3.2.0 update**, given as a `.nup` or `.nx` file or as ExeFS and RomFS folders. Other updates are not supported.

**If you play with a DualSense and detailed haptics (RenHDrum), please update**: 0.7.3 crashes there after about 20 minutes.

**This update takes longer than usual on NVIDIA cards, once**: the driver now knows the game as DKB Recomp, so the shaders it had stored under the old name are built again. From 0.7.3 it took 9 minutes here on a Ryzen 7 5700X; later updates are back to a few minutes.

## What is new since 0.7.3

### Frame rate
- **A late frame no longer drops the game to 30 fps (#819, #853, #860)**: the game's own timing shows every frame twice as long as soon as one runs late, and stays there until the scene gets lighter. Now a late frame costs its own delay and nothing else. Measured on a Ryzen 7 5700X held to two logical processors, tutorial cave: 30 fps before, 47 now; in the Emerald Rush on three, frames over 25 ms went from about 340 to about 40 per run. A PC that always holds 60 sees no change.
- This is **F1 > Display > Frame rate > Allow higher frame rates**, on by default now. To get the console's own timing back, turn it off there or set `realtime = 0` in `dkb.ini`. If your `dkb.ini` already says `realtime`, your choice stays.
- **Check your frame rate limit**: a limit other than 60 did nothing while that option was off. If you once set 30 or 40, the game now follows it.

### Shorter stops on a first visit
- **The setup now prepares the finished shader pipelines of a list we ship**, so the driver no longer builds them while you play. First visit to a layer on an RTX 5060 Ti: the longest stop went from about 1.5 to 0.8 seconds in the Lagoon and from 2.7 to 1.1 in the Tempest Layer, with far fewer objects appearing late. The setup takes about a minute longer. Not tested on AMD or Intel.

### Crashes and sound
- **Crash after about 20 minutes with RenHDrum (#821, #762)**: while a DualSense shows no sound output of its own, the haptics library asked for the audio system every 5 seconds, and the 256th request restarted it under the game. 0.7.0 and 0.7.1 went silent at that point, 0.7.3 closed. The game now takes it once for the whole run.
- **Crash when picking up a banana in a crowded place (#818)**: the game's list of objects for the GPU to test has room for 256, and one pass read past its end.
- **Crash when Windows runs out of memory (#851)**: Windows then refuses to read a file, and the game closed at once. It now tries again for up to 15 seconds. If it still fails, the message says to let Windows manage the page file.
- **Graphics device lost on Intel when closing the map (#814)**: with `replay_threads` at 2 or more, as in `preset = lowspec`. Found with the reporter's tests.

### Older processors (no AVX2)
- **Stalls of several seconds when a lot of terrain breaks (#842, thanks @haefik)**: on a processor without AVX2 and FMA3 (Intel before 2013, for example an i7-3770 or i7-4930K), each fused multiply-add of the game went through a slow software routine. It is computed directly now, with the same result. Measured on a Ryzen 7 5700X set up like those processors, breaking terrain for two minutes: 11.6 ms of processor time per frame before, 4.9 ms after, and 1 % lows of 48 fps instead of 32. These PCs recompile the whole game once in this update.

### DualSense
- **RenHDrum 0.9.1 (thanks @byronlai99, #854)**: the detailed haptics library and the code that drives it are updated. **Keep the RenHDrum box ticked in the setup**: this version does not accept the older library and falls back to plain rumble with it. @byronlai99 tested the merged code on a DualSense over Bluetooth; we have no DualSense here, so please report anything odd.
- **The triggers follow what DK does (thanks @wazerxo, #834, asked in #802)**: L2 while he rolls; R2 while he digs a chunk out, carries it, aims and throws it, and a knock when the ground is too hard to dig. On game version 3.2.0, with a DualSense and F1 > Controls > Detailed haptics on Auto. Each trigger has its own strength there (70 % to start with, 0 % turns it off).

### HUD
- **More HUD options (#704, thanks @SixelAlexiS90)**, all in F1 > Display and off by default: the Bananergy meter (shown, dynamic, only when it fills up, hidden), the consumables apart from the other counters, the opacity of the whole HUD, and a whistle option: holding L brings back the objective or everything that is hidden.
- **A hidden element no longer flashes** when the game shows its HUD again after a menu.

### Picture
- **Stereoscopic 3D (thanks @victoria4dx, #816)**: the game drawn from two cameras, for 3D displays: side by side, over-under, or LeiaSR displays without glasses (Acer SpatialLabs, Samsung Odyssey 3D). F1 > Display > Stereoscopic 3D, off by default, game version 3.2.0 only. It costs about as much GPU time as two pictures, and DLSS, FSR and frame generation pause while it is on. Its author tested the glasses-free mode on a Samsung Odyssey 3D; here we only compared the two views side by side. [How to use it](https://github.com/Lucas-blip-png/dkb-pc-recomp/blob/bananza/docs/stereo-3d.md).
- **The wardrobe (thanks @wazerxo, #825 and #830)**: no more dark copy of DK and Pauline with ambient occlusion on (#798, #824), and no more flat patches over the picture on ultrawide and 16:10 screens (#760, measured by @cirnoice9).
- **`preset = lowspec` keeps the textures as they are on Intel UHD and Iris (#814)**: they read the game's texture format themselves, and the preset made the GPU unpack it all the same.

### Mods
- **A mod can bring its own code module (thanks @trulyomega, #836)**: the setup compiles an `exefs/subsdk0` to `subsdk9` from a Switch-layout mod into the game, and it starts before the game's own code. Off by default, because such a module is the mod author's program running on your PC: set `mod_code = 1` in `dkb.ini`, then run the setup again. Tested with a small module of ours; no published mod was tested yet. [How mods work](https://github.com/Lucas-blip-png/dkb-pc-recomp/blob/bananza/docs/mods.md).

### Setup, menu and other fixes
- **macOS: the setup finds .NET 10 when Homebrew's newer one comes first (thanks @wazerxo, #833, reported by @Alountk in #832).**
- **Right-click the arrows of a volume to jump to 0 % or 100 % (thanks @Sven-Dawitz, #835).**
- **Vulkan drivers see the game as "DKB Recomp" (thanks @joske, #817)**, no longer as TotK Recomp, so per-application driver settings can tell them apart.
- **`oq_visible = 1`** is a test for objects that vanish at some angles (#826, #827): with it the game hides nothing because of an occlusion query.
- **Intel Arc**: the oldest driver known to play is 32.0.101.9261 (#3).

## Issues fixed or answered

#760, #762, #798, #802, #818, #821, #824, #832, #852 (a newer Intel driver). Fixed here and waiting for a player to confirm: #704, #814, #819, #842, #851, #853, #860. Still waiting on players: #450, #769, #775, #776, #807, #826, #827, #831, #855.

## Thanks

wazerxo (#825, #830, #833, #834), byronlai99 (#854), victoria4dx (#816), trulyomega (#836), Sven-Dawitz (#835), joske (#817), cirnoice9 (#760), haefik (#842), Alountk (#832), SixelAlexiS90 (#704), INFINITY99K (the measurements around #837 to #841), and everyone who sent logs, saves and recordings here or through RecompLauncher. Thank you.

## Download

| Package | For | Status |
|---|---|---|
| `DKB-Launcher.exe` | Windows 10/11 x64 | The simplest way. Put it in a folder of its own and start it. It downloads the tools zip below, checks its SHA-256, builds the game from your dump, has a Settings page, and asks before each later release (docs/installer.md, "Launcher and updates"). |
| `DKB-Setup-<version>-windows.zip` | Windows 10/11 x64 | Supported. Carries its own tools and the installer window: unpack, run `DKB-Setup.exe`, pick your dump. |
| `dkb-release.txt` | the launcher | The version, file names, sizes and SHA-256 the launcher checks. |
| `DKB-Setup-<version>-linux-x86_64.tar.gz` | Linux x86-64, kernel 6.7 or later | Preview. Source package with `setup.sh`. You install the system packages it lists (`./setup.sh --check`), then it runs the command-line installer. |
| `DKB-Setup-<version>-x86_64.AppImage` | Linux x86-64 (SteamOS, any distribution with glibc 2.31 or later) | Preview. Self-contained: bundles Python, LLVM and a sysroot, so no system packages are needed. Make it executable and run it. |
| `DKB-Setup-<version>-aarch64.AppImage` | Linux on 64-bit ARM | Preview. The same as the x86-64 AppImage. |
| `DKB-Setup-<version>-macos-arm64.zip` | macOS 14.4 or later, Apple silicon | Preview. Same idea with `setup.command`; the game runs on MoltenVK. The native Metal back end (`DKB_GPU=metal`) needs macOS 26 and a build with the macOS 26 SDK (Xcode 26); otherwise the game stays on MoltenVK and says why. |

## Requirements (Windows)

- NVIDIA GPU with a recent driver (tested on an RTX 5060 Ti and an RTX 3070 Ti Laptop). AMD and Intel are experimental (#3); RADV performance on Linux is tracked in #668, Intel Iris Xe in #666.
- 16 GB of RAM plus a large page file; 32 GB is comfortable. Cards with 4 GB of video memory should use `preset = 1` or `2` (docs/requirements.md).
- A controller is recommended. Switch 2 controllers on USB work without Steam (`pad_libusb`, docs/controls.md).
- Handhelds: the device profiles are starting points (Steam Deck, ROG Ally, Legion Go, MSI Claw); tester numbers are welcome in #671 and the tester guide.

## Known issues

- Crashes without a reproduction here yet: #126 (Lagoon to Hilltop tunnel), #642 and #573 (game objects freed while in use), #707, and one save that closes the game while it loads (#807). A save or an input recording (F1) helps most.
- On AMD cards on Windows, the first visit to a scene can stop for a few seconds while the driver builds its pipelines (#794); the next visits do not.
- Stray particles (sparks, orange droplets) in some places on AMD's Windows driver (#524, #571), and on one laptop a coloured haze around the player that comes and goes (#450).
- On CPUs with 4 to 6 threads, heavy scenes such as the Hilltop Layer stay around 50 to 56 fps on 4 threads, limited by the game's own code (#141). `draw_distance = 50` draws about 45 % fewer objects.
- macOS runs well below full speed: Metal has no geometry stage and no 64-bit floats, so both are emulated (#769, #151).
- DLSS with `scene_res = full` runs as DLAA at the full output size, which costs a lot of GPU time at 4K (#709); `scene_res = auto` is the fast setting.

## Reporting a bug

Open an issue with the log (`logs/dkb.log`), the build line at its top (`dkb 0.7.4+<commit>`), your GPU and driver, and what you did before it failed. F1 > Menu > Save bug report packs the logs, `dkb.ini` and the last input recording into one zip. **Never share generated files, keys or screenshots that show game content.** Questions and chat: the [Discord server](https://discord.gg/kCkDsqu37y) (#help, #bugs, and #brasil in Portuguese).

## Support the project

Tips go to [ko-fi.com/lucasblippng](https://ko-fi.com/lucasblippng) or [GitHub Sponsors](https://github.com/sponsors/Lucas-blip-png), once or monthly. A tip pays for time on the project; it buys no game files, builds or early access, and everything stays open source. The current goal is US$20 a month for the Claude Pro plan used to work on the project. Starring the repository and sharing it with people who know GPUs, ARM64 or the Switch helps too.

Roadmap: #10.

**Full Changelog**: https://github.com/Lucas-blip-png/dkb-pc-recomp/compare/v0.7.3...v0.7.4
