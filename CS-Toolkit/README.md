# CS Toolkit

External visual customization utility for Windows 11. The first milestone focuses on a configurable crosshair editor and a lightweight overlay.

## Current milestone

- Dear ImGui desktop interface with a dark graphite theme and green accents.
- Crosshair preview and controls for dot size, line length, thickness, center gap and visibility.
- HSV controls and a full color picker with RGB/HEX display.
- Optional rainbow hue animation.
- Existing visual settings remain in `settings.ini`.
- Application-only preferences (including interface language) are stored separately in `%APPDATA%\\CS Toolkit\\app.ini`.
- The render loop sleeps while the menu is hidden; game-window discovery is throttled to reduce idle CPU use.
- Direct3D initialization falls back to WARP software rendering when hardware initialization fails.
- External crosshair overlay that follows the detected game client area.
- Shift+Enter global hotkey to show/hide the full-window menu over the game.
- Crosshair arms use symmetric geometry; the app opts into per-monitor DPI awareness and reports the detected client resolution.

## Build

The project is built by GitHub Actions on Windows x64.

1. Open the **Actions** tab.
2. Select **CS Toolkit — Windows x64**.
3. Download the `CS-Toolkit-Windows-x64` artifact from a successful run.

Local build requirements: Visual Studio 2022 C++ workload, CMake 3.24+, Git.

## Important limitations

- The overlay does not inject into the game or read/write game memory.
- Exclusive fullscreen may block external overlays. Borderless/windowed mode is recommended.
- The in-game menu is a separate topmost window positioned over the game client; it is not injected into the game. Shift+Enter toggles it.
- The custom crosshair is centered against the detected Windows client area. If the game is scaled internally or uses unusual letterboxing, verify alignment at the displayed client resolution.
- The native CS 1.6 crosshair is still controlled by the game itself and is not automatically hidden/changed by this build. Game-specific AWP detection and reactive movement styles are not implemented.
- Only visual customization is included; no automated aiming, recoil, firing, movement or matchmaking actions.

## License

Dear ImGui is fetched from its upstream repository at build time under its own license. Project code is provided for personal experimentation.
