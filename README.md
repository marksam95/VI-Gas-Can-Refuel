# GasCanRefuel

A gameplay mod for larp based **VISE** that lets you manually refuel vehicles using a Jerry Can, featuring real-time liter tracking, automatic fuel cap detection, and customizable vehicle overrides.

---

## Features

- **Manual Jerry Can Refueling**: Walk up to any combustion vehicle while holding a Jerry Can (`WEAPON_PETROLCAN`) to interact directly with its fuel cap.
- **Real-Time Fuel & Can Tracking**: Live HUD prompt showing exact vehicle tank liters (`current / max L`) and remaining Jerry Can fuel (`L` and `%`).
- **Smart Fuel Cap Detection**: Automatically locates the fuel cap bone across cars, trucks, vans, and motorcycles (with height-adjusted interaction radius for taller vehicles).
- **Electric Vehicle Filter**: Automatically ignores electric vehicles that do not use petrol tanks.
- **Safe Input Lock**: Disables weapon switching, dropping, firing, phone, and vehicle entry while pouring so the can cannot be lost or duplicated mid-refuel (camera look, map, and pause remain available).
- **Unified Hot-Reloadable Config (`GasCanRefuel.ini`)**: Customize refueling rates, interaction distances, Jerry Can capacity, input lock, and per-vehicle fuel cap positions with live reload support.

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
2. When the **REFUEL VEHICLE** prompt appears near the fuel cap, press the interaction key to start pouring.
3. Press the interaction key again (**STOP**) at any time to stop refueling and keep the remaining fuel in your Jerry Can.

---

## Configuration (`GasCanRefuel.ini`)

`GasCanRefuel.ini` is created automatically in the same folder as the `.asi` and reloads live in-game whenever you save changes:

```ini
[Settings]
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

[FuelCapOverrides]
; Fine-tune fuel cap position for specific vehicles
; Format: <model_name_or_hex_hash> = <outward_m> [, <dx>, <dy>, <dz>]
; Example:
; digger = 0.25
; 0xC5D7B9CD1CA9D5DE = 0.25, 0.0, 0.0, 0.0
```
