# TODO

Ideas for capk, roughly in order of usefulness. Each new feature should get a small example app.

## Features
- [x] **Assets**: pack `apps/NAME/assets/` into the APK; `capk_asset()` reads one.
- [ ] **Saving state**: `capk_save()` / `capk_load()` (files in `internalDataPath`) are done.
      Still to do: `onSaveInstanceState` and the `savedState` that `onCreate` receives.
- [x] **Sound with AAudio**: `platform/include/aaudio/AAudio.h`, `libaaudio.syms`, and
      `capk_audio_start()` in the runtime. Waydroid plays sound when pulseaudio is installed
      (`scripts/waydroid.sh`), but only the phone gives the low-latency path. Later: audio input
      (recording); an automated test that records the null sink and checks the pitch.
- [ ] **Sensors with `ASensorManager`** (in libandroid; events come through the ALooper):
      accelerometer, gyroscope. Waydroid has none.
- [ ] **Launcher icon**: `tools/arsc.c` writes a minimal `resources.arsc` with one drawable. The
      icon could be drawn with `gfx.c` and saved as a PNG that uses stored (uncompressed) deflate
      blocks.
- [ ] **JNI helper with no Java code**: through `activity->vm` and `activity->clazz`, for
      vibration, toasts, the clipboard, opening a URL, real window insets (instead of the 48dp
      guess) and Unicode characters from the soft keyboard. Needs a hand-written `jni.h`.
- [ ] **Networking**: sockets and `getaddrinfo` in `libc.syms`, plus the INTERNET permission;
      plain HTTP only (no TLS).
- [ ] **UI helpers**: buttons (with hit-testing) and text layout in the runtime.
- [ ] **Testing on a device**: `make -C tests device` installs each app under Waydroid, takes a
      screenshot with `adb exec-out screencap` and checks some pixels.
- Later, maybe: EGL/GLES, the camera (`libcamera2ndk`), TrueType text, image decoding with
  `AImageDecoder` (API 30, above the current minSdk of 29).

## Example apps
- [x] **paint**: finger painting with several fingers, smooth strokes from historical points,
      saved between runs, palette loaded from an asset
- [ ] **tilt**: balls that roll toward the low side of the phone (sensors; bounce's physics)
- [x] **keys**: on-screen piano and synthesizer (AAudio, multi-touch, hardware keyboard)
- [ ] **devinfo**: screen density, SDK version, orientation, screen size, ABI (`AConfiguration`)
- [ ] **stopwatch/timer**: lifecycle, larger text, timers with `ALooper_addFd` and timerfd
- [ ] **a small original game** (snake-style or a tile puzzle) with a saved high score
- [ ] **calc**: UI helpers, key events
