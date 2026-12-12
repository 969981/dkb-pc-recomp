DKB Recomp 0.7.0: a static recompilation of *Donkey Kong Bananza* (Switch 2) to a native Windows exe with a Vulkan renderer. It is still experimental (0.x). This release is about the picture and the frame rate: ambient occlusion, FXAA, Intel XeSS, high-resolution and far shadows, a draw distance setting, NVIDIA Reflex, a choice of DLSS model, DLSS on Linux, AMD's machine-learning frame generation on Linux, and the RomFS read straight from your `.nup` files.

**The packages hold no game data, and no release ever will.** You build the game on your own PC from your own dump of **1.0.0 or the 3.2.0 update**, given as a `.nup` or `.nx` file or as ExeFS and RomFS folders. Other updates are not supported.

## What is new since 0.6.0

### Picture (F1 > Display, all off by default)
- **Ambient occlusion** (`ao = medium|high`), adapted from Super Odyssey's GTAO: contact shadows in corners and under objects.
- **FXAA** (`smaa = fxaa`): the cheapest anti-aliasing, one compute pass instead of SMAA's three.
- **Intel XeSS** as an upscaler (`upscaler = xess`, Windows), with Intel's `libxess.dll` beside `dkb.exe`.
- **Decoration draw distance** (`draw_distance`, 100 % by default): at 50 % the game draws about 45 % fewer objects a frame, for weak CPUs and GPUs.
- **High-resolution shadows** (`shadow_high`, a 4096 shadow map) and **far shadows** (`shadow_far`, the sun's shadow reaches 700 m instead of 350).
- **Minimal HUD** (`hud_minimal`, #704): the gold, chip, item, balloon and bottle counters slide out and stay out. The hearts stay. A HUD that comes back only when a number changes is still open in #704.

### Upscalers and frame generation
- **DLSS model** (`dlss_preset`, F1 > Display under DLSS, #727): Automatic, J, K, L or M. Automatic keeps K, and L in Ultra Performance.
- **DLSS on update 3.2.0 at the default `dlss_mode = auto`** and at `ultra_performance`, where 0.6.0 fell back to the game's own upscaler.
- **DLSS Super Resolution on Linux (#715, thanks @roverdrubber)**, through the proprietary NVIDIA driver's NGX; setup fetches the model after you accept NVIDIA's license.
- **AMD FSR 4 machine-learning frame generation on Linux (#713, #714, thanks @roverdrubber)**: `frame_gen_by = fsr4` at 2x. Setup makes the shader pack from AMD's own DLL after you accept AMD's license; nothing of AMD's is in the release. Tested on RADV with an RX 7900 XTX. On Windows it stays a `dkb.ini` setting for developers.
- **Cheaper DLSS before tonemapping (#703, thanks @Marjaperse)**, and its follow-ups across split submissions and for the texture LOD bias (#693, #694).

### Frame rate
- **NVIDIA Reflex** (`reflex = 1`, or `2` with boost; F1 > Frame rate), through `VK_NV_low_latency2`: a C rewrite of Hookshot's.
- **"Match monitor" frame rate limit** (`fps_limit = match`): the monitor's rate divided evenly to the ceiling, 72 fps on a 144 Hz monitor.
- **59.94 Hz and 119.88 Hz monitors** no longer drop a frame every 17 s: the 60 Hz ticks follow the monitor's real rate when it is within 0.5 %.
- **The real-time step ceiling stops at 240 fps** (#411): lifting it no longer runs Emerald Rush at an unbounded rate.

### Sound, language and controls
- **Music volume** (`music_volume`, F1 > Sound), on the game's own music submix.
- **More game languages in F1 > Game (#677)**: English (UK), Français (Canada), Español (Latinoamérica), and Thai on 3.2.0.
- **DualSense speaker volume (#729, thanks @Marjaperse)**: `renhdrum_speaker` (F1 > Controls), 0 mutes the controller speaker and keeps the haptics and adaptive triggers.
- **RenHDrum detailed haptics on Linux (#699, thanks @EdiBOI25).**
- **Map screen keys**: the 3D map has built-in mouse and wheel defaults on top of your `bind_map_` lines (#637).

### Setup and loading
- **The RomFS read straight from your `.nup` files (#545)**: tick "Use the RomFS where it is" and setup checks every file in place instead of writing the 9 GB `romfs.bin`.
- **Linux setup**: an install path with a space no longer breaks the shader translator build (#702), and the lifter's `numpy` and Arch's `tk` are listed (#712).
- **macOS setup** builds the shader translator with Apple's own clang and linker (#695).
- **Intel GPUs: Quit game closes at once (#3)** instead of waiting up to minutes for a pipeline build.

### Fixes
- The boss name card keeps its width on ultrawide displays (#701, thanks @cirnoice9).
- A shader program taken over mid-draw can no longer mix two programs' data (#700, thanks @roverdrubber), plus #696's review follow-ups.
- macOS: the MoltenVK terrain stays in fewer render passes (#697) and builds again (#692), thanks @anthonyyya.
- NVN 2 calls the game makes are all recorded or documented as harmless (#6 closed).

### For testers (off by default)
- `DKB_GPU_TIMESTAMPS=1`: GPU timestamps that follow the GPU busy time. `DKB_SPIRV_INLINE=1`: inlined shader helpers. `DKB_ZSTD_NATIVE=1`: the host's zstd for the game's `.zs` files. `DKB_TRACE=dirty`: the dirty-page census. RomFS slow-read lines now split the read from making the game's buffer writable (#706).

## Issues fixed or answered

#3 (Quit game on Intel), #6, #411, #545, #637, #677, #695, #702, #704 (the Minimal HUD; the dynamic one stays open), #706, #708, #709, #712, #727. (Checked on 12 Dec against the issues closed since v0.6.0.)

## Thanks

roverdrubber (DLSS on Linux #715, AMD's ML frame generation #713 and #714, #696, #700), Marjaperse (DualSense speaker volume #729, the cheaper pre-tonemap scan #703, #693, #694), EdiBOI25 (RenHDrum on Linux, #699), anthonyyya (macOS, #692 and #697), cirnoice9 (the boss card on ultrawide, #701), joaqu1m (the game languages, #677), and the people whose logs found the bugs: Galcian79 (#702), maximalgamer-gif (#710, #712), andot and HomeStarRunnerTron (#695, #708), Zagrack (#3), NoireOvO (#411), mihkeh (#545), lautaroignacio (#450), slumlorddaddy (#709), Paulnou (#706), evanft (#727) and everyone who sent saves and recordings. Thank you.

## Download

| Package | For | Status |
|---|---|---|
| `DKB-Launcher.exe` | Windows 10/11 x64 | The simplest way. Put it in a folder of its own and start it. It downloads the tools zip below, checks its SHA-256, builds the game from your dump and offers each later release with one click (docs/installer.md, "Launcher and updates"). |
| `DKB-Setup-<version>-windows.zip` | Windows 10/11 x64 | Supported. Carries its own tools and the installer window: unpack, run `DKB-Setup.exe`, pick your dump. |
| `dkb-release.txt` | the launcher | The version, file names, sizes and SHA-256 the launcher checks. |
| `DKB-Setup-<version>-linux-x86_64.tar.gz` | Linux x86-64, kernel 6.7 or later | Preview. Source package with `setup.sh`. You install the system packages it lists (`./setup.sh --check`), then it runs the command-line installer. |
| `DKB-Setup-<version>-x86_64.AppImage` | Linux x86-64 (SteamOS, any distribution with glibc 2.31 or later) | Preview. Self-contained: bundles Python, LLVM and a sysroot, so no system packages are needed. Make it executable and run it. |
| `DKB-Setup-<version>-macos-arm64.zip` | macOS 14.4 or later, Apple silicon | Preview. Same idea with `setup.command`; the game runs on MoltenVK. The native Metal back end (`DKB_GPU=metal`) needs macOS 26 and a build with the macOS 26 SDK (Xcode 26); otherwise the game stays on MoltenVK and says why. |

## Requirements (Windows)

- NVIDIA GPU with a recent driver (tested on an RTX 5060 Ti and an RTX 3070 Ti Laptop). AMD and Intel are experimental (#3); RADV performance on Linux is tracked in #668, Intel Iris Xe in #666.
- 16 GB of RAM plus a large page file; 32 GB is comfortable. Cards with 4 GB of video memory should use `preset = 1` or `2` (docs/requirements.md).
- A controller is recommended. Switch 2 controllers on USB work without Steam (`pad_libusb`, docs/controls.md).
- Handhelds: the device profiles are starting points (Steam Deck, ROG Ally, Legion Go, MSI Claw); tester numbers are welcome in #671 and the tester guide.

## Known issues

- Crashes without a reproduction here yet: #126 (Lagoon to Hilltop tunnel), #642 and #573 (game objects freed while in use), #707. A save or an input recording (F1) helps most.
- Stray particles (sparks, orange droplets) in some places on AMD (#524, #571), and a dark orange haze in one frozen-layer room on one laptop (#450).
- On CPUs with 4 to 6 threads, heavy scenes such as the Hilltop Layer stay around 50 to 56 fps on 4 threads, limited by the game's own code (#141). `draw_distance = 50` draws about 45 % fewer objects.
- DLSS with `scene_res = full` runs as DLAA at the full output size, which costs a lot of GPU time at 4K (#709); `scene_res = auto` is the fast setting.

## Reporting a bug

Open an issue with the log (`logs/dkb.log`), the build line at its top (`dkb 0.7.0+<commit>`), your GPU and driver, and what you did before it failed. F1 > Menu > Save bug report packs the logs, `dkb.ini` and the last input recording into one zip. **Never share generated files, keys or screenshots that show game content.** Questions and chat: the [Discord server](https://discord.gg/kCkDsqu37y) (#help, #bugs, and #brasil in Portuguese).

## Support the project

Tips go to [ko-fi.com/lucasblippng](https://ko-fi.com/lucasblippng) or [GitHub Sponsors](https://github.com/sponsors/Lucas-blip-png), once or monthly. A tip pays for time on the project; it buys no game files, builds or early access, and everything stays open source. The current goal is US$20 a month for the Claude Pro plan used to work on the project. Starring the repository and sharing it with people who know GPUs, ARM64 or the Switch helps too.

Roadmap: #10.

**Full Changelog**: https://github.com/Lucas-blip-png/dkb-pc-recomp/compare/v0.6.0...v0.7.0
