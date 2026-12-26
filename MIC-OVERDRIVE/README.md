# MIC OVERDRIVE

Windows desktop microphone processor with bass enhancement, saturation, delayed self-monitoring, and WebRTC AEC3 echo cancellation.

## Audio setup

1. Set the physical microphone as the Windows default input device.
2. Keep the Windows default playback device set to the endpoint where game/system sound is actually heard (normally headphones).
3. Select `CABLE Input` as the processing output in this app.
4. Select `CABLE Output` as the microphone in the game or voice application.
5. Select headphones as the BASS TEST output. Do not use speakers for self-monitoring.

The app uses Echoff to capture the Windows default microphone and WASAPI loopback reference, timestamp-align the two streams, and process them with WebRTC AEC3. The app displays AEC readiness and measured suppression when the capture backend reports it.

## Important limits

AEC is only able to cancel acoustic echo represented in the captured Windows playback reference. It cannot remove a duplicated microphone route inside another application, echo generated on the remote participant's device, or audio played through an unrelated output endpoint. AEC quality depends on device drivers, endpoint routing, microphone/speaker geometry, and actual hardware testing. This is not a guaranteed 99% removal claim.

The echo capture layer is an alpha-stage open-source project. The Windows build and basic startup are checked by CI, but the final echo performance must be validated on the target PC using a repeatable playback-and-microphone test.

## BASS TEST

BASS TEST plays the processed microphone through the selected headphones with an adjustable delay. It is off by default and stops when processing stops.

## Build

GitHub Actions creates the Windows executable. Download the `MIC-OVERDRIVE-Windows` artifact from a successful Actions run.
