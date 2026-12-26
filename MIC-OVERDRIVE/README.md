# MIC OVERDRIVE

Windows desktop app for real-time microphone bass enhancement, saturation, loopback-referenced echo cancellation, and delayed self-monitoring.

## Build

GitHub Actions builds a Windows executable. Download the `MIC-OVERDRIVE-Windows` artifact from the successful Actions run.

## Audio routing

1. Install VB-CABLE separately.
2. Select your physical microphone as input.
3. Select `CABLE Input` as the processing output.
4. Select `CABLE Output` as the microphone in your game or voice app.
5. Select your normal headphones as the BASS TEST monitor output.
6. Start processing. Use BASS TEST only when you want to hear the processed microphone; stop it when finished.

## Echo control

The app captures the selected/default Windows playback device through WASAPI loopback and uses it as the reference for an adaptive NLMS echo canceller. This is a lightweight experimental AEC, not the full WebRTC AEC3 implementation. It can reduce acoustic echo when the reference playback device is correct and the timing is aligned. It cannot remove a duplicate microphone route created inside another application, nor echo generated on another person's device.

The reference alignment slider adjusts the playback reference offset. If AEC makes the voice sound worse, turn AEC off or adjust the alignment.

## Safety and limitations

Use headphones for BASS TEST; speakers can feed the processed voice back into the microphone and create acoustic feedback. The app includes a peak limiter and conservative output ceiling. It does not silently change other applications' microphone settings.
