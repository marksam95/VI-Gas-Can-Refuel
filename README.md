# GasCanRefuel

A gameplay mod for **Grand Theft Auto VI** (`1.0.2.1`) built with **VISE** that lets you manually refuel vehicles using a Jerry Can, featuring real-time liter tracking, automatic fuel cap detection, and customizable vehicle overrides.

---

## Features

- **Manual Jerry Can Refueling**: Walk up to any combustion vehicle while holding a Jerry Can (`WEAPON_PETROLCAN`) to interact directly with its fuel cap.
- **Real-Time Fuel & Can Tracking**: Live HUD prompt showing exact vehicle tank liters (`current / max L`) and remaining Jerry Can fuel (`L` and `%`).
- **Smart Fuel Cap Detection**: Automatically locates the fuel cap bone across cars, trucks, vans, and motorcycles (with height-adjusted interaction radius for taller vehicles).
- **Electric Vehicle Filter**: Automatically ignores electric vehicles that do not use petrol tanks.
- **Safe Input Lock**: Disables weapon switching, dropping, firing, phone, and vehicle entry while pouring so the can cannot be lost or duplicated mid-refuel (camera look, map, and pause remain available).
- **Custom Overrides (`GasCanRefuel_overrides.ini`)**: Fine-tune fuel cap coordinates or disable specific vehicle models via an external `.ini` file with live reload support.

---

## Requirements

- **Grand Theft Auto VI** (`1.0.2.1`)
- **VISE** (Script Hook / ASI Loader)

---

## Installation

1. Build or download the release archive (`GasCanRefuel.asi`).
2. Copy `GasCanRefuel.asi` into your GTA VI `plugins/` or game root directory where VISE loads `.asi` modules.
3. Launch the game.

---

## Usage

1. Equip a **Jerry Can** and approach a vehicle's fuel cap.
2. When the **REFUEL VEHICLE** prompt appears near the fuel cap, press the interaction key to start pouring.
3. Press the interaction key again (**STOP**) at any time to stop refueling and keep the remaining fuel in your Jerry Can.