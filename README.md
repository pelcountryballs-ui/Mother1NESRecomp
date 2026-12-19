# Mother1NESRecomp

<a href="https://recomplauncher.com"><picture><source media="(prefers-color-scheme: dark)" srcset="https://recomplauncher.com/assets/press/launcher/badge-light.svg"><img alt="Get it on RecompLauncher" src="https://recomplauncher.com/assets/press/launcher/badge-dark.svg" height="48"></picture></a>

Cycle-accurate static recompilation of **Mother 1 / EarthBound Beginnings (NES)** using [nesrecomp](https://github.com/mstan/nesrecomp) and the shared `recomp-ui` Dear ImGui launcher and runtime menu. No ROM or ROM-derived generated code is included.

## Features

* **Cycle-Accurate Static Recompilation** (`nesrecomp` cycle backend, 95%+ native C execution, ~3× faster overworld than early builds via native intervals and `NESRECOMP_HEADROOM_COUNTERS=0`).
* **True Widescreen Overworld** (`16:9`, `21:9`, `32:9`, `Fit`, `Stock 4:3`) decoding 64×64 chunks, 16×16 metatiles, animated CHR, and off-screen sprites (`SPRITE_OBJECTS`). Title, naming, and battle screens stay cleanly centered on black.
* **Smooth 60fps & Ultra 120fps Interpolation** (zero 8-sprite-per-scanline flicker, optional 120Hz sub-frame camera/sprite interpolation, 60Hz VSync stall guard).
* **Multi-ROM Language Selector** (`Esc` → `Language / ROMs`): switch between **English (USA)**, **Português (PT-BR — live hot-swap, zero reset, full native speed!)**, **日本語 (Japan)**, and custom ROMs.
* **PT-BR & English In-Game Menu** (`Auto (Follow ROM)`, `English`, `Português (PT-BR)`) translating menus, controls, shortcuts, status messages, and toasts live.
* **Live Rebalance & QoL (`Gameplay` / `Jogabilidade`):**
  * Presets: `Original`, `Balanced (Recommended)`, `Easy / Story`, and `Custom`.
  * Independent live controls: **Enemy HP** (`50%–125%`), **Enemy ATK/DEF** (`50%–125%`), **EXP Multiplier** (`1x–4x`), **Money Multiplier** (`1x–4x`), **PSI PP Cost** (`50%–100%`), and **Encounter Rate** (`100%`, `-40%`, `-65%`, `0%`).
  * **Fair Battles:** replaces instant-KO `PK Beam γ` with `PK Beam β`, `Stone Origin` with Bash, `Super Bomb` with `Bomb`, and disables surprise death explosions/flames on regular foes (scripted battles preserved).
  * **Auto-Run 2×:** walk at double speed automatically in the USA overworld (hold `B` to walk slowly).
  * **Full PP on Save:** automatically refills 100% party PP when saving at a phone (updating the exact 16-bit save slot checksum).
  * **Fast Battle Text:** drops battle message lag from 33 frames to 1 frame.
  * Dynamic table signature scanning supports USA, PT-BR, Japan (`Mother (Japan)`), and ROM hacks that move banks.
* **Fast-Forward Toggle with Audio (`Shortcuts` / `Atalhos`):**
  * Mode: `Toggle` (default — press `Tab` / `RT` once) or `Hold`.
  * Speed: `2x` (default), `3x`, `4x`, or `Uncapped`.
  * Audio: `Off (Muted)`, `On (Classic Speedup)` (box-filter downsampling), or **`On (Keep Pitch)`** (real-time WSOLA time-stretch preserving musical pitch).
* **Live In-Game Control Rebinding (`Controls` & `Shortcuts`):**
  * Rebind all Player 1 buttons and host shortcuts for keyboard, controller buttons, triggers/axes, and **button combos** (e.g. `Back+Start`).
  * Includes **Preferred Controller** selector (keyboard stays active alongside it), **Analog Stick Deadzone** (`5%–95%`), **duplicate-binding conflict warnings**, and **Reset Controls to Default**.
* **Clean Audio Default:** `band-limited` synthesis by default (switchable to `legacy` live).
* **Mod Packages & HD Packs:** compiled with `MODS` + `HD_PACKS` (`GAME_ID: mother1`), ready for Mesen-compatible HD packs and `mods/packages/` plugins.
* **CI & Cross-Platform:** GitHub Actions validates patches, manifests, PowerShell/shell syntax, and `cyc_input_test` on Ubuntu & Windows. Linux/macOS helper script included (`build_linux.sh`).
* **Portable & RecompLauncher-ready:** unzip anywhere and run `Mother1NESRecomp.exe`, or install directly via [RecompLauncher](https://recomplauncher.com).

## ROM

Supply your own legally obtained ROM:

- **Base ROM (recommended):** `Earth Bound (USA) (Proto).nes` (Mapper 4 / MMC3, battery SRAM, 1 player)
  - Full file (with 16-byte iNES header): `524304` bytes, CRC32 `F5EF5002`
  - PRG/CHR payload (header stripped): CRC32 `00F0FBBC`
- **Also supported:** `Mother (Japan).nes` (`393232` bytes, CRC32 `282A5CAA`) and compatible US-based translations (e.g. PT-BR).

## CLI Options

| Flag | Values | Description |
| :--- | :--- | :--- |
| `--widescreen` | `stock \| 16:9 \| 21:9 \| 32:9 \| fit` | Overworld widescreen aspect mode (default: `16:9`) |
| `--smooth` | `stock \| 60 \| 120` | Frame smoothness (default: `60`) |
| `--lang` | `en \| ptbr \| jp \| custom1 \| custom2` | Active language slot |
| `--lang-rom` | `<path.nes>` | Load and activate a custom ROM |
| `--ptbr-rom` | `<path.nes>` | Register (and activate) a PT-BR ROM |
| `--jp-rom` | `<path.nes>` | Register a Japanese Mother ROM |
| `--balance` | `original \| balanced \| easy` | Difficulty / rebalance preset |
| `--encounters` | `original \| reduced \| low \| none` | Random encounter rate |
| `--run` | `original \| auto` | Overworld run mode |
| `--menu-lang` | `auto \| en \| ptbr` | In-game menu and toast language |

## Build (Cycle Backend — Windows x64)

Fetch pinned submodules first:

```bat
setup.bat
```

Configure and build (CMake automatically applies `patches/nesrecomp-msvc-cli.patch` and `patches/nesrecomp-ff-controls.patch` to `nesrecomp/`):

```bat
cmake -S . -B build-release -G "Visual Studio 17 2022" -A x64 -DNESRECOMP_BACKEND=cycle -DNESRECOMP_ROM="C:\path\to\Earth Bound (USA) (Proto).nes"
cmake --build build-release --config Release --parallel
```

Create a portable, ROM-free Windows release archive:

```powershell
.\package_windows.ps1 -Version 1.0.4
```

### Build (Linux / macOS)

```bash
./setup.sh
./build_linux.sh /path/to/Earth_Bound_USA.nes
```

> _Based on [mstan/Mother1NESRecomp](https://github.com/mstan/Mother1NESRecomp) and [nesrecomp](https://github.com/mstan/nesrecomp)._

## Third-party material

Mother, EarthBound Beginnings, Nintendo, and the associated game artwork and
assets are trademarks or copyrighted material of Nintendo and their respective
owners, including APE Inc. and Pax Softnica. This project is unofficial and is
not affiliated with or endorsed by Nintendo or those companies.

`boxart.tga` is adapted from the North American EarthBound Beginnings cover
used for Nintendo Switch Online. It is included only for identification and
launcher presentation. Source:
<https://images.launchbox-app.com/9085238f-b09f-4960-a251-61e3ebed990f.jpg>

## License

For this project's code covered by the [PolyForm Noncommercial License](LICENSE),
[PERMISSIONS.md](PERMISSIONS.md) grants standing permission for voluntary
donations, sponsorships, and advertising revenue, including support for broader
development initiatives. Payment must not buy access to the software, games
built with it, or their updates, features, or game content, including early access.

Matthew Stanley has authority from the relevant copyright holders to grant
these permissions for the project's PolyForm-covered code. Third-party
components and code explicitly licensed under other terms retain those terms.

PolyForm Noncommercial 1.0.0 — see [`LICENSE`](LICENSE). Third-party
components retain their own licenses.

