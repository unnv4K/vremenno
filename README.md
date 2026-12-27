# Telegram Window Clicker

Windows 11 utility for selecting a Telegram Desktop window, previewing its captured client area, choosing a click point, and sending timed background mouse messages to that window.

## Build locally
Install .NET 8 SDK, then run:
```powershell
dotnet publish .\TgWindowClicker\TgWindowClicker.csproj -c Release -r win-x64 --self-contained true -p:PublishSingleFile=true
```

## GitHub Actions
Open **Actions → Build Telegram Window Clicker → Run workflow**. Download the `Telegram-Window-Clicker-win-x64` artifact.

## Important limitations
- Background click delivery depends on how Telegram Desktop handles posted mouse messages.
- Window capture uses Windows `PrintWindow`; some rendering modes may return a blank or incomplete frame.
- The target window should remain open. Minimized windows may not capture correctly.
- This is a coordinate-click prototype; it does not yet detect buttons by image.
