# WSE2 Android

**Play Mount & Blade: Warband with WSE2 on your Android phone, mods and all.**

WSE2 Android runs your own copy of Warband's WSE2 (the 64-bit Warband Script Enhancer 2) on a
phone. It is the same game you play on Windows: the same campaign, the same battles, the same
mods. On top of that it adds touch controls, controller support and phone-friendly settings.

> You need your own copy of Mount & Blade: Warband with WSE2. The app contains no game files, and
> it is not made by or affiliated with TaleWorlds Entertainment.

## What it is

Warband was made for Windows PCs. Its only official version for ARM chips, the kind phones use, was
made for the NVIDIA Shield, and people now also run it unofficially on Android phones. But it is the
original Warband, without WSE2, so it has the same problems as the original game: it can't run heavy
mods, and when you try one it simply crashes. The other way to play on a phone is an emulator,
which imitates a Windows PC while the game runs and costs a lot of speed.

WSE2 Android works differently. It runs WSE2, the 64-bit Warband that big mods like World of Vasnar
are built for. Before you play, it **translates the game's own program into code
your phone's processor runs directly**, once. You can do this on a Windows PC in about 15 minutes, or
on the phone itself in a few hours. After that the game runs as a phone program:
- the game's logic, AI and scripts run as translated phone code;
- its graphics go to the phone's GPU through Vulkan;
- its sound goes to Android's audio system.

Nothing is emulated while you play.

Because it is the real game, your mods behave as they do on Windows. Saves are the game's own
files, so you can move them between your PC and your phone.

## How it compares

### Phone and laptop, side by side

Both run World of Vasnar, a large Warband mod.

| | **Phone** (low-midrange) | **Laptop** (potato) |
| --- | --- | --- |
| Device | OPPO Reno 11, MediaTek Dimensity 7050, Mali-G68 GPU, 12 GB | HP EliteBook 840 G3, Intel Core i5-6300U, Intel HD 520, 8 GB |
| How it runs Warband | WSE2 Android | Windows, the normal way |
| Screen | 2412 × 1080 | 1920 × 1080 |
| Menus | 60 fps (the cap) | — |
| World map | about 50 fps, steady | not measured |
| Big battle | 18–35 fps | about 29 fps |
| Start of a very large battle | about 16 fps | not measured |

The phone has 25% more pixels to draw than the laptop's screen. In big battles, both are limited
by how fast their graphics chip can fill those pixels, so they end up close.

The very large battle was measured on 23 December 2026 with version 0.1.19, on the High preset. The
other phone numbers are from 12 December 2026, and the laptop was measured in early December 2026, in
the same kind of big battle.

**Loading is faster on the phone.** Loading Paradigm Chronotest, another big mod, took about
**90 seconds on the phone** and **about 103 seconds on the laptop** at the phone's settings (99
seconds at the laptop's usual settings). Both were measured in early December 2026.

### Memory and heat on the phone

Measured on 12 December 2026 in one session: menus, the world map and a big battle.

| | |
| --- | --- |
| Memory, at most | about 3.2 GB |
| Memory, while playing | about 1.2–1.8 GB in use; Android also keeps about 2.5 GB compressed in the background |
| Battery temperature | 36–38 °C, and it went down during play |
| Android's heat level | "light" to "moderate" the whole session, never "severe" |

That session was about 9 minutes, so longer play may run warmer. If the phone gets hot, the app
can lower the frame rate or detail by itself ("Thermal headroom throttling" in the settings).

### Getting faster

Version 0.1.19, with World of Vasnar on the same phone:

| | Before | After | Gain |
| --- | --- | --- | --- |
| Start of big battles | 12 fps | 16 fps | **about 35% higher fps** |
| Start-up to the main menu | 115 s | 57 s | **about 50% less time** |
| Peak memory | 3.7 GB | 3.2 GB | **about 14% less** |

Results vary by phone, mod and battle size.

The speed changes don't lower the picture quality, and the parts of the game rewritten in the phone's
own code are made to give the same results as the original. They are tested against the original
program.

## Differences from playing on Windows

**The same:**
- the game itself: campaign, battles, scripts, AI and saves;
- mods: anything in `Modules/` loads as it does on Windows;
- the picture: the goal is to match Windows exactly, including shadows and WSE2's own shaders.

**Added for phones:**
- **Touch controls** that change with the scene: battle, world map, menus, trade and dialogue.
- **A controls editor**, from the launcher and in game, to move and resize buttons, change icons
  and choose your phone's keyboard or an external keyboard for typing. The keyboard opens by
  itself when the game wants text.
- **Controller support**, with vibration, adjustable stick speed and deadzone, and two-button combos.
- **Keyboard and mouse support**, over Bluetooth or USB, with the same keys as on a PC.
- **Mod hotkeys:** extra keys a mod adds are found automatically, and you can put them on a button.
- **Opt-in gyro aiming** in battle, and **pinch-to-zoom** on the world map.
- **Frame-rate cap, sharpening (FSR), anti-aliasing (FXAA) and texture size limits**, so you can
  trade looks for speed and battery.
- **A save manager** for your saves and their backups, with character import, export and editing.
- **Nine app languages:** English, Arabic, Chinese (Simplified), German, Japanese, Portuguese, Brazilian
  Portuguese, Russian and Spanish.
- **Update notices:** the app tells you when a new version is out.
- **Per-mod profiles:** controls and settings are kept separately for each mod.

**Still missing or rough:**
- Big battles often run below 30 fps on a phone like the Reno 11, and very large ones start at about
  16 fps.
- Grass and faraway troops can shimmer while you move. Turning on MSAA 2x or 4x in the graphics options
  helps, but can lower the frame rate.
- The sound can distort for a moment in battles. This is being looked into.
- Napoleonic Wars and Viking Conquest: their post-processing effects are not prepared on the PC yet.
- It is version 0.1, so expect bugs. After you close the game, its report is in your Warband
  folder as `wse2_report.txt`. Attach it when you report one.

## What you need

- An Android phone with **Android 10 or newer**, a **64-bit processor** and **Vulkan** graphics
  (almost every phone from the last few years).
- Your own **Mount & Blade: Warband** with **WSE2** version 1.1.5.6, 1.1.5.8 or 1.1.5.9
  (`mb_warband_wse2_x64.exe`), and any mods you want to play.
- About **400 MB** of free space for the prepared game, plus your Warband folder.
- Recommended: a **Windows PC with WSL** to prepare the game in about 15 minutes instead of hours.

## Getting started

1. **Install the app:** download the latest APK from this repository's
   [Releases](https://github.com/dariusaTUFFjr/openwse2/releases) page.
2. **Copy your Warband folder to the phone,** mods included.
3. **Open the app and choose that folder.** It finds your mods by itself.
4. **Prepare the game, once:**
   - **On a PC (fast):** double-click `tools\prepare_for_phone.bat`. It writes
     `wse2-prepared-for-phone.zip` to your Downloads folder. Copy that zip into the Warband folder
     on your phone.
   - **On the phone:** just press Play and leave it to finish. It saves its progress, so you can
     stop and continue later.
5. **Press Play.** If you made a zip on the PC, the app asks before using it.

After an app update you sometimes need to prepare the game again. The release notes say when.

To make the game faster on your own phone, turn on Advanced > "Record performance profile (PGO)",
then play a few battles and some time on the world map. Save the profile and prepare the game on
the PC again with it. The parts you play most are then built for speed.

## For developers

How it works inside, how to build and test it, and the project's history are in
[docs/DEVELOPERS.md](docs/DEVELOPERS.md).

## License

The app's own code and tools: MIT (see [LICENSE](LICENSE)). Mount & Blade: Warband belongs to
TaleWorlds Entertainment, and WSE2 belongs to its authors. Neither is included here.
