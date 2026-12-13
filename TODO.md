# TODO

Ideas for capk, roughly in order of usefulness. Each new feature should get a small example app.

## Features
- [x] **Assets**: pack `apps/NAME/assets/` into the APK; `capk_asset()` reads one.
- [ ] **Saving state**: `capk_save()` / `capk_load()` (files in `internalDataPath`) are done.
      Still to do: `onSaveInstanceState` and the `savedState` that `onCreate` receives.
- [ ] **Sound with AAudio** (`libaaudio.so`, a plain C API with a callback): add a `.syms` file
      and a header. No sound under Waydroid (its PulseAudio socket is a placeholder), so test on
      the phone.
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
- [ ] **keys**: on-screen piano or tone generator (AAudio, multi-touch)
- [ ] **devinfo**: screen density, SDK version, orientation, screen size, ABI (`AConfiguration`)
- [ ] **stopwatch/timer**: lifecycle, larger text, timers with `ALooper_addFd` and timerfd
- [ ] **a small original game** (snake-style or a tile puzzle) with a saved high score
- [ ] **calc**: UI helpers, key events
