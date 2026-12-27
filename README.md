# GasCanRefuel

A gameplay mod for larp based **VISE** that lets you manually refuel vehicles using a Jerry Can, featuring real-time liter tracking, automatic fuel cap detection, configurable control modes, in-game VISE Menu integration, and multi-language support.

---

## Features

- **Manual Jerry Can Refueling**: Walk up to any combustion vehicle while holding a Jerry Can (`WEAPON_PETROLCAN`) to interact directly with its fuel cap.
- **Flexible Control Modes**: Choose between **Single Press Toggle** (press once to pour, press again to stop) or **Hold-to-Refuel** (hold to pour, release to stop), plus an **Alternate Interaction Key** option to avoid accidental vehicle entry.
- **Real-Time Fuel & Can Tracking**: Live HUD prompt showing exact vehicle tank liters (`current / max L`) and remaining Jerry Can fuel (`L` and `%`).
- **Smart Fuel Cap Detection**: Automatically locates the fuel cap bone across cars, trucks, vans, and motorcycles (with height-adjusted interaction radius for taller vehicles).
- **Electric Vehicle Filter**: Automatically ignores electric vehicles that do not use petrol tanks.
- **Safe Input Lock**: Disables weapon switching, dropping, firing, phone, and vehicle entry while pouring so the can cannot be lost or duplicated mid-refuel (camera look, map, and pause remain available).
- **In-Game VISE Menu & Hot-Reloadable Config (`GasCanRefuel.ini`)**: Adjust all settings live via **VISE Menu → Extensions & Custom Menus → GasCan Refuel** or by editing `GasCanRefuel.ini` directly, including reset-to-defaults and per-vehicle fuel cap overrides.
- **Built-In Localization**: Automatically detects your system UI language (`Language = auto`) or lets you switch languages live from the menu or config file.

---

## Requirements

- **Xbox Game** (`1.0.2.1`)
- **VISE** (Script Hook / ASI Loader)

---

## Installation

1. Build or download the release archive (`GasCanRefuel.asi`).
2. Copy `GasCanRefuel.asi` into your game `plugins/` or game root directory where VISE loads `.asi` modules.
3. Launch the game. A default `GasCanRefuel.ini` file will be generated automatically next to the `.asi` on first run.

---

## Usage

1. Equip a **Jerry Can** and approach a vehicle's fuel cap.
2. When the **REFUEL** prompt appears near the fuel cap:
   - **Single Press Mode (`HoldToRefuel = 0`)**: Press the interaction key to start pouring, and press it again (**STOP**) at any time to stop and keep the remaining fuel in your Jerry Can.
   - **Hold Mode (`HoldToRefuel = 1`)**: Hold the interaction key for `HoldDurationMs` to start pouring, and release the key at any time to stop.
3. *(Optional)* Customize settings at any time through **VISE Menu → Extensions & Custom Menus → GasCan Refuel** or by editing `GasCanRefuel.ini` directly (changes reload live in-game).

---

## Configuration (`GasCanRefuel.ini`)

`GasCanRefuel.ini` is created automatically in the same folder as the `.asi` and reloads live in-game whenever you save changes:

```ini
[Settings]
; Menu and custom prompt language: auto = detect Windows UI language, or ISO code like en, it (default: auto)
Language = auto

; Total Jerry Can capacity in liters (default: 15.0)
GasCanCapacityLiters = 15.0

; Pouring speed in liters per second (default: 0.5)
PourRateLitersPerSec = 0.5

; Maximum distance in meters at which the fuel cap dot is visible (default: 3.5)
DotVisibleRadiusM = 3.5

; Maximum distance in meters to interact with the fuel cap (default: 1.0)
InteractRadiusM = 1.0

; Prompt text refresh interval in seconds while pouring (default: 0.25)
UiUpdateIntervalSec = 0.25

; Lock non-essential player inputs while refueling: 1 = enabled, 0 = disabled (default: 1)
LockPlayerWhileRefueling = 1

; Use alternate interact prompt key to avoid vehicle entry conflicts: 1 = alternate (0xC0B37A4C), 0 = default (0x86466347) (default: 1)
AlternateKey = 1

; Refuel control mode: 0 = single press toggle, 1 = hold to pour & release to stop (default: 0)
HoldToRefuel = 0

; Hold duration in milliseconds required to start pouring when HoldToRefuel = 1 (default: 550)
HoldDurationMs = 550

[FuelCapOverrides]
; Fine-tune fuel cap position for specific vehicles
; Format: <model_name_or_hex_hash> = <outward_m> [, <dx>, <dy>, <dz>]
; Example:
; digger = 0.25
; 0xC5D7B9CD1CA9D5DE = 0.25, 0.0, 0.0, 0.0
```
