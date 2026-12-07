DKB Recomp 0.6.0: a static recompilation of *Donkey Kong Bananza* (Switch 2) to a native Windows exe with a Vulkan renderer. It is still experimental (0.x). This release is about handhelds, mods and debugging, with contributors' work on macOS (MoltenVK rendering and a native Metal back end), co-op motion and optional DLSS before tonemapping.

**The packages hold no game data, and no release ever will.** You build the game on your own PC from your own dump of **1.0.0 or the 3.2.0 update**, given as a `.nup` or `.nx` file or as ExeFS and RomFS folders. Other updates are not supported.

## What is new since 0.5.7

### Handhelds
- **Device profiles.** The Steam Deck profile became a table with the ROG Ally family, the Legion Go family and the MSI Claw, found from the firmware's vendor, product and board names. `device_profile` takes `auto`, `desktop`, `deck`, `ally`, `legiongo`, `claw` or `handheld`. The values are starting points until testers send measurements.
- **The settings shortcut on Windows handhelds** (View + Menu) and `menu_scale` are in the tester guide.

### Mods
- **Mod manager (F1 > Mods).** Every folder in `mods/` is a mod: a `romfs/` root, the Atmosphere `contents` layout or the folder itself, with an optional `mod.toml`. Order and disabled mods go in `mods_order` and `mods_disabled`, and the tab shows conflicts.
- **Mod zips.** Setup unpacks each `mods/*.zip` into `mods/<name>/`.
- **Code patches.** Setup applies IPS, IPS32 and IPSwitch `.pchtxt` files from a mod's `exefs` folder (Eden's offsets and build-id matching) before it builds the game. Changing them needs setup again.

### Debugging and bug reports
- **One-click bug report** (F1 > Menu > Save bug report): a zip with the logs, `dkb.ini`, the system summary and the last input recording, with your user folder shown as `~`.
- **A recording is a whole repro.** Input recording now also writes `scenarios/<date>-<time>/` beside `dkb.exe`: the input with waits at screen changes, a copy of the save it started from and a `scenario.toml` that `tools/scenario.py` replays.
- **Debug tab** (F1 > Debug, behind `debug_menu = 1`): live frame, replay, draw, pipeline, VRAM and stall numbers, and the debug switches.
- **Which functions run in one game state** (`DKB_FNPROF=1`): the game counts how often each of its functions runs, `MARK` lines in an input script split the run into windows, and `tools/fnprof_diff.py` lists the functions that run only in some of them. It found the map screen's enter and exit handlers for #637 (docs/dkb-testing.md).
- **The stall dump** also reports the pipeline side (jobs, the Intel cache gate, which lock is held).
- **Smaller debug fixes (thanks @anthonyyya and @kylianbrun).** `DKB_SHOTS` pictures are written on their own threads, and one that can't be written is skipped and logged (#685). The executor's skip warnings repeat at the 10th, 100th and so on with a count (#682). `DKB_MEMORY=verify` no longer reports the write-back race of a held part (#674).

### Controls and language
- **Keyboard button prompts (#637, #370).** Setup draws your keyboard keys into the game's button prompts from the `bind_` lines of `dkb.ini`; F1 > Controls > Button Prompt Style has **Keyboard**.
- **Map keys (#637, thanks @SpaceFrags).** `bind_map_<button>` lines in `dkb.ini` apply only while the map is open, so the map can have its own keyboard and mouse layout. Buttons without a line keep the normal keys, and the mouse wheel can now be bound too (`key:wheel_up`, `key:wheel_down`), for example for the map's zoom. F1 > Controls edits them: switch Bindings for to Map.
- **Brazilian Portuguese** for the settings menu and the performance overlay (#669), picked by `menu_lang = pt-BR` or a Portuguese system language. F1 > Game > Game language also offers the game's own Brazilian Portuguese (#678), and Polish on 3.2.0 (#688), thanks @joaqu1m.
- **Co-op motion (#670, thanks @cirnoice9).** Player 2's gyro now drives Pauline's six-axis handle from her own controller, also behind Steam Input, and two different controller models no longer swap their motion.

### Performance and image
- **Map stutter (#661).** Opening or closing the map no longer makes a 56-60 ms frame: GPU renders into mirrored targets are stamped from one write-watch snapshot per submission.
- **Breaking terrain (#570).** A burst of game mutex hand-offs (2,000-3,000 in one frame) no longer costs two Windows wake-ups each: on desktop CPUs with more than 8 logical processors (not under a handheld profile, where the CPU and GPU share one power budget), a thread about to sleep on a game mutex first waits 20 us for it (`DKB_MUTEX_SPIN`). The worst frame while punching terrain went from 34.6 ms to about 30 ms.
- **Intel Iris Xe (#645, #666).** The boot shader prebuild no longer holds the game back at idle priority on Intel, and stops before the exit save. Not yet confirmed on an Iris Xe: reports are welcome in #666.
- **DLSS and FSR on 3.2.0 (#649, thanks @roverdrubber).** With `dlss_mode = auto` and a temporal upscaler the scene is drawn at 2.25, so the upscaler writes the whole display.
- **Less smearing with DLSS, FSR 3.1 and FSR 4 (#580, #584, thanks @roverdrubber and @oshoubber).** Characters, props and terrain that move on their own now get their own motion vectors by default, so a turning head or a moving platform no longer leaves a trail. It costs about 0.2 ms a frame, and `objmv = 0` turns it off. Particles and see-through effects still use the camera's motion. Without a temporal upscaler it does nothing.
- **The shader cache is saved during play (#673, thanks @kylianbrun).** After 3 s without a new pipeline (at most 2 min after the first new one), so a crash no longer throws away what was built since the start.
- **Cheaper write-watch queries on Linux 6.10 and later (#662, thanks @the-cashman and @kylianbrun).** The kernel's fast path for written pages cuts the query cost to about a third at a level entry, on AMD and NVIDIA (`DKB_WW_FAST`, on by default).
- **Ultrawide edge HUD (#659, thanks @cirnoice9).** The Bananergy ring keeps its Bananza badge: only the hearts move to the edge. Rerun setup once to rebuild the overlays.
- **Ultrawide menus and dialogs (#672, thanks @cirnoice9).** The heading, boss and dialog plates that are captures or flat fills reach the screen's edges on 3.2.0.
- **Ultrawide skills menu (#658, thanks @cirnoice9).** DK and Pauline in the status tab keep their proportions: the live 3D portrait pane is widened by the display's factor.
- **Optional: DLSS before tonemapping (#647, thanks @Marjaperse).** `dlss_pre_tonemap = 1` (F1, under DLSS, on 3.2.0) upscales the 3D scene in linear HDR before the game's bloom, tonemapping and colour grading, which then run at full resolution. This means less shimmer on highlights and sparks, for a little more GPU time and VRAM. Off by default.
- **Optional on Linux/RADV (#664, #667, thanks @the-cashman).** `DKB_PAR_FB=1` keeps big passes sliced across feedback restarts, and `DKB_FENCE_EARLY=1` signals the game's fence before the upscaler. Both are off by default until more RADV numbers are in (#668).
- **CPU accuracy (#683, #684, thanks @anthonyyya).** FRSQRTS no longer overflows under directed rounding, and the Vulkan recorder sets its wake event only once per sleep.

### Setup and launcher
- **RecompLauncher.** The update and DLC are separate inputs, a failed setup step ends on one line with the reason, and the README has the RecompLauncher badge (thanks @Xarishark).
- **More of the game on the launcher's page.** Window mode, the frame rate limit (with 120 and monitor refresh behind the experimental Allow higher frame rates), the performance preset, an Open Mods Folder button, the system requirements, and a title ID check for the verified-copy badge. The game now creates its `mods` folder at the first start.
- **Faster updates (#646, thanks @byronlai99).** An ordinary update keeps the installed game data when its checkpoint still matches (sizes, dates and the index), instead of hashing the whole RomFS again. `--verify`, or picking the sources again, still checks everything.
- **RenHDrum 0.7.2, and optional (#675, thanks @byronlai99).** Setup fetches the newer DLL, and unticking Download RenHDrum (`--renhdrum off`) skips it and keeps a DLL you placed yourself.
- **UltraWide and 16:10 layouts are optional (#689, thanks @byronlai99).** If you play at 16:9, untick Generate UltraWide & 16:10 files (`--wide-layouts off`) to skip about 460 MB of layouts. Layout folders already there are left alone.
- **Setup no longer hangs when a code generator process dies (#686, thanks @TheHalfrican).** The chunks it had are generated again, at most twice in a new set of processes and then in setup's own.
- **Linux setup in a folder with a space (#690, thanks @JochemKuipers).** NuGet's cache goes to the first writable folder without a space, and setup refuses only when there is none.
- **Reruns without the copy** ask for it when an update or DLC you picked once was deleted, and no abbreviated options are taken on the command line (#653, #654).
- **The Russian and Chinese launcher texts** are no longer mojibake.
- **Fixes:** fullscreen is set before the window is shown (#639), and a saved fullscreen or borderless mode applies again at start instead of opening windowed (#644, thanks @rebelancap); `audio_period` for devices that crackle (#576); starting without `audio_period` in `dkb.ini` works again.

### macOS (preview)
- **MoltenVK rendering (#680, #681, thanks @anthonyyya).** The tests build and run on Apple silicon. The renderer routes the queues, emulates the geometry stage Metal lacks with a compute pass, so destructible terrain draws, and passes storage-buffer lengths in push sets. Click to capture the mouse. All of it applies only on macOS.
- **A native Metal back end** (#151, #628, thanks @LiamTheCreat0r): replay on its own thread, the present's filters, SMAA and the menu, and pipelines built at boot. It needs the macOS 26 SDK. Destructible terrain is still missing (no geometry stage).

## Issues fixed or answered

#370, #570, #576, #584, #637, #639, #644, #645, #649, #653, #654, #658, #659, #661, #666, #669, #671, #675, #678, #686, #690. (Checked on 5 Dec against the issues closed since v0.5.7: #499, #533, #582, #634, #641 and #650 were fixed before 0.5.7 or answered, not fixed here. Check again at the tag.)

## Thanks

anthonyyya (the macOS work, #680-#685), roverdrubber (#656), kylianbrun (#673, #662, #674), byronlai99 (#646, #661, #675, #689), the-cashman (#662, #663, #664, #665, #667 and the RADV notes in #668), Xarishark (#651, #653, #654 and the RecompLauncher work), LiamTheCreat0r (the Metal back end, #628), Marjaperse (#647, #648), cirnoice9 (#670 and the ultrawide layouts), joaqu1m (#679, #688), TheHalfrican, JochemKuipers, NoireOvO, infinite99ks, SpaceFrags, Fhyson and everyone who sent logs and saves. Thank you.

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

- Crashes without a reproduction here yet: #126 (Lagoon to Hilltop tunnel), #411 (entering an Emerald Rush challenge level, only with the 120 fps ceiling lifted by `realtime_max_fps = 0`; the default keeps it) and #642 (a freed object reached at main+0x85df08). A save or an input recording helps most.
- Stray particles (sparks, orange droplets) in some places (#524, #571).
- On CPUs with 4 to 6 threads, heavy scenes such as the Hilltop Layer stay around 40 to 45 fps (#141).
- Some NVN 2 calls are accepted but not recorded (#6).

## Reporting a bug

Open an issue with the log (`logs/dkb.log`), the build line at its top (`dkb 0.6.0+<commit>`), your GPU and driver, and what you did before it failed. F1 > Menu > Save bug report packs the logs, `dkb.ini` and the last input recording into one zip. **Never share generated files, keys or screenshots that show game content.** Questions and chat: the [Discord server](https://discord.gg/kCkDsqu37y) (#help, #bugs, and #brasil in Portuguese).

## Support the project

Tips go to [ko-fi.com/lucasblippng](https://ko-fi.com/lucasblippng) or [GitHub Sponsors](https://github.com/sponsors/Lucas-blip-png), once or monthly. A tip pays for time on the project; it buys no game files, builds or early access, and everything stays open source. The current goal is US$20 a month for the Claude Pro plan used to work on the project. Starring the repository and sharing it with people who know GPUs, ARM64 or the Switch helps too.

Roadmap: #10.

**Full Changelog**: https://github.com/Lucas-blip-png/dkb-pc-recomp/compare/v0.5.7...v0.6.0
