# Telegram Window Clicker

Windows 11 utility for selecting a Telegram Desktop window, previewing its client area, choosing a click point, and sending timed background mouse messages to that window while another application is in the foreground.

## Build locally
Install .NET 8 SDK, then run:
```powershell
dotnet publish .\TgWindowClicker\TgWindowClicker.csproj -c Release -r win-x64 --self-contained true -p:PublishSingleFile=true
```

## GitHub Actions
Open **Actions → Build Telegram Window Clicker → Run workflow**. Download the `Telegram-Window-Clicker-win-x64` artifact.

## Background-click behavior
- Clicks are sent as window messages; the app does not move the physical cursor or activate Telegram.
- The click timer runs on a background thread, so it does not depend on the clicker's UI message loop.
- The selected point is routed to the Telegram child window under that coordinate when Windows exposes one.
- Telegram must process posted mouse messages for the target action to work. Some Telegram controls or rendering/input modes may ignore synthetic background messages.
- This is not a game-input tool: it does not send clicks to osu!, CS 1.6, or other games.
- Window capture uses Windows `PrintWindow`; some rendering modes may return a blank or incomplete frame. Minimized windows may not capture correctly.
