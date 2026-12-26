# MIC OVERDRIVE — Gaming Microphone Processor

Windows microphone processor for Steam games and other voice applications.

## Signal routing

Physical microphone -> MIC OVERDRIVE processing -> VB-CABLE Input -> VB-CABLE Output selected as the recording device in Steam / games.

The app captures only the selected physical microphone. It does not capture system playback, game audio, Discord/Steam incoming voices, or any loopback reference. It does not monitor the microphone back to the user's headphones. Your normal Windows playback device remains unchanged, so you hear other players normally while they receive the processed microphone signal.

## Setup

1. Install VB-Audio Cable.
2. In MIC OVERDRIVE select your physical microphone as input.
3. Select "CABLE Input" as the virtual microphone output.
4. Start processing.
5. In Steam Voice settings, choose "CABLE Output" as the microphone. Also select it in individual games if they override the Steam device.
6. Make sure the physical microphone is not selected in parallel in Steam, the game, or voice chat software. Select only the virtual cable to avoid duplicate/raw audio.

## Processing

- Four-band voice EQ: bass, low-mid, presence, treble.
- Noise gate.
- Basic peak compression.
- Output level and safety limiting.
- Real-time mono capture at 48 kHz, with processing on a worker thread.

## Important

This is a one-way microphone path. It intentionally does not include acoustic echo cancellation because it does not capture playback audio and is intended for headphone gaming. If other people hear echo, first check that the physical mic is not also selected elsewhere and that speakers are not feeding sound back into the microphone.

The current version does not install a custom Windows audio driver. VB-CABLE provides the virtual recording endpoint. Processing latency and stability must still be tested on the target PC and audio devices.

## Build

GitHub Actions creates the Windows executable. Download the `MIC-OVERDRIVE-Windows` artifact from a successful Actions run.
