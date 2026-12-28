# OpenWSE2

**Play [Mount & Blade: Warband](https://www.taleworlds.com/en/Games/Warband) with WSE2 on your Android phone, mods and all.**

OpenWSE2 (**WSE2 Android** on your phone) runs your own copy of Warband's WSE2, the 64-bit Warband Script
Enhancer 2. It is the same game you play on Windows: the same campaign, the same battles, the same mods. No
streaming, and no Windows emulator running underneath: the game's code is translated once into code your
phone runs directly, then started from a launcher built for touch screens.

> [!WARNING]
> **This is version 0.1.** Campaigns, battles and large mods can be played on a real phone, but almost all testing
> was done on one phone. Expect bugs. See [Project status](#project-status).

## Screenshots

Taken on a phone, an OPPO Reno 11.

![The launcher with the Play button and the installed modules](docs/screenshots/launcher.jpg)

| Battle | Battle in a mod | World map |
| --- | --- | --- |
| ![Fighting looters at sunset](docs/screenshots/battle-sunset.jpg) | ![Troops gathering around a banner in a forest](docs/screenshots/battle-forest.jpg) | ![The town of Praven on the world map](docs/screenshots/world-map.jpg) |

| Town | Dialogue | Inventory |
| --- | --- | --- |
| ![Standing outside a town's gate](docs/screenshots/town.jpg) | ![A merchant offering a job](docs/screenshots/dialogue.jpg) | ![The inventory with outfit, arms and goods](docs/screenshots/inventory.jpg) |

## The game

Mount & Blade: Warband is a medieval action RPG by [TaleWorlds Entertainment](https://www.taleworlds.com/). You
ride through Calradia with your own warband, trade, take sides, besiege castles and fight in the middle of your
own battles. WSE2 is a newer, 64-bit version of its engine made by fans. Big mods like World of Vasnar are
built for it.

Warband's only official version for ARM chips, the kind phones use, was made for the NVIDIA Shield, and people
now also run it unofficially on phones. But it is the original Warband, without WSE2, so mods that need WSE2 do
not run on it. The other way is an emulator, which imitates a Windows PC while the game runs and costs a lot of speed.

**You need to own the game.** OpenWSE2 includes no game files. You need your own copy of Mount & Blade: Warband
with **WSE2 1.1.5.6, 1.1.5.8 or 1.1.5.9** (`mb_warband_wse2_x64.exe`).

Because it is the real game, your mods behave as they do on Windows. Saves are the game's own files, so you can
move them between your PC and your phone.

## The launcher

On first start, choose your Warband folder. The launcher finds your mods by itself. It works upright and in
landscape.

| Screen | What it does |
| --- | --- |
| **Home** | Starts the chosen mod. Also opens the controls editor and your saves. |
| **Modules** | All the mods in your `Modules` folder. |
| **Settings** | Graphics, frame rate, battle size, difficulty, sound, vibration, cheats and languages. |
| **Advanced** | Storage, graphics driver, performance profiles and reports. |

**Per-mod profiles.** Controls and settings are kept separately for each mod.

**Saves.** A save manager for your saves and their backups, with character import, export and editing.

**Speed or looks.** A frame-rate cap, sharpening (FSR), anti-aliasing (FXAA) and texture size limits let you trade
looks for speed and battery.

**App languages.** English, Chinese (Simplified), German, Japanese, Portuguese, Brazilian Portuguese, Russian,
Spanish and Arabic. The game's own language is a separate setting and
uses the translations in your Warband folder.

**Updates.** The app tells you when a new version is out.

## Playing

**Touch.** The buttons change with the scene: battle, world map, menus, trade and dialogue. Pinch to zoom on the
world map, and turn on gyro aiming for battles if you like it. Android's Back opens a panel with the frame rate,
picture, controls and sound.

**Controls editor.** From the launcher or in the game, move and resize every button and change its icon.

**Mod hotkeys.** Extra keys that a mod adds are found automatically, and you can put them on a button.

**Controller.** Works with vibration, adjustable stick speed and deadzone, and two-button combos.

**Keyboard and mouse.** Work over Bluetooth or USB, with the same keys as on a PC. Without one, your phone's
keyboard opens by itself when the game wants text.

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

## Trying it out

**You need**

- A phone with **Android 10 or newer**, a **64-bit processor** and **Vulkan** graphics (almost every phone from the
  last few years)
- Your own Warband folder with WSE2, and any mods you want to play
- About **400 MB** of free space for the prepared game, plus your Warband folder
- Recommended: a **Windows PC with WSL**, to prepare the game in about 15 minutes instead of a few hours

**1. Install the launcher**

Download the APK from the [latest release](https://github.com/dariusaTUFFjr/openwse2/releases/latest) and install it.

**2. Copy the game**

Copy your Warband folder to the phone, mods included. Open the app and choose that folder.

**3. Prepare the game, once**

- **On a PC (fast):** double-click `tools\prepare_for_phone.bat`. It writes `wse2-prepared-for-phone.zip` to your
  Downloads folder. Copy that zip into the Warband folder on your phone. The app asks before using it.
- **On the phone:** just press **Play** and leave it to finish. It saves its progress, so you can stop and continue later.

**4. Press Play**

After an app update you sometimes need to prepare the game again. The release notes say when.

> [!CAUTION]
> Only use a prepared zip that **you** made. It contains program code that runs inside the app. A zip made from the
> game is also not yours to share.

**Making it faster on your phone.** In **Advanced**, open the developer tools and turn on **Record performance profile (PGO)**, then play a few battles
and some time on the world map. Save the profile and prepare the game on the PC again with it. The parts you play
most are then built for speed.

**Reporting a bug.** After you close the game, its report is in your Warband folder as `wse2_report.txt`. Attach it to
an [issue](https://github.com/dariusaTUFFjr/openwse2/issues), and say which phone and mod you use.

## Project status

| Area | State |
| --- | --- |
| Launcher, mods, saves and settings | Work |
| Preparing the game | Works, on a PC or on the phone |
| Campaign, world map, towns and trading | Work on the test phone |
| Battles | Work. Big ones often run below 30 fps on a phone like the Reno 11, and very large ones start at about 16 fps |
| Saving and loading | Work |
| Touch controls, controller, keyboard and mouse | Work |
| Picture | Made to match Windows, including shadows and WSE2's own shaders. Grass and faraway troops can shimmer while you move; MSAA 2x or 4x in the graphics options helps, but can lower the frame rate |
| Sound | Works, but can distort for a moment in battles. This is being looked into |
| Large mods | World of Vasnar and Paradigm Chronotest have been played on the test phone |
| Napoleonic Wars and Viking Conquest | Their post-processing effects are not prepared on the PC yet |

## How it works

1. **Translate.** A tool in the app, also available for the PC, converts the game's 64-bit Windows code to ARM64
   using LLVM.
2. **Replace Windows.** OpenWSE2 supplies its own versions of the Windows functions that the game calls.
   Graphics go to the phone's GPU through Vulkan, and sound goes to Android's audio system.
3. **Speed up.** Some of the busiest parts of the game are rewritten in the phone's own code. They are made to give
   the same results, and are tested against the original program.

How to build and test it, and the project's history, are in [docs/DEVELOPERS.md](docs/DEVELOPERS.md).

## Contributing

Bug reports and pull requests are welcome, especially reports from other phones. Never attach game files, translated
code or a prepared zip.

## Legal

OpenWSE2 is a fan project. It is not affiliated with or endorsed by TaleWorlds Entertainment or the makers of WSE2.
Mount & Blade: Warband belongs to TaleWorlds Entertainment, and WSE2 belongs to its authors. Neither is included here.

The app's own code and tools are available under the [MIT License](LICENSE).
