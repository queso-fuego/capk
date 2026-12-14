# TODO

Ideas for capk, roughly in order of usefulness. Each new feature should get a small example app.

## Features
- [x] **Assets**: pack `apps/NAME/assets/` into the APK; `capk_asset()` reads one.
- [x] **Saving state**: `capk_save()` / `capk_load()` for files in `internalDataPath`, and
      `capk_keep()` for a struct kept across a restart (`onSaveInstanceState` and the
      `savedState` that `onCreate` receives); hello, bounce, tilt, keys and fetch use it.
- [x] **Sound with AAudio**: `platform/include/aaudio/AAudio.h`, `libaaudio.syms`, and
      `capk_audio_start()` in the runtime. Waydroid plays sound when pulseaudio is installed
      (`scripts/waydroid.sh`), but only the phone gives the low-latency path.
- [x] **Sensors**: `<android/sensor.h>` and `capk_sensor_start()`, events on the main
      thread's ALooper, off while paused. Waydroid has none.
- [x] **Waydroid sound delay**: touch to speaker was ~400 ms (timed with a microphone).
      PulseAudio's rewinds into dmix (341 ms buffer) left Android's sound a whole buffer late
      while it reported 5 ms; `scripts/waydroid.sh` now turns rewinds off and suspends the idle
      sink. The AAudio buffer also starts at one burst and grows on underruns
      (`runtime/audio.c`): 1080 frames here instead of 1920. Now ~60 ms. Most of the rest is
      Waydroid's HAL (`audio.primary.waydroid.so`): a hardcoded 1024-frame period, so no fast
      mixer.
- [x] **Launcher icon**: `icon.c` draws it at build time (`tools/mkicon.c`, `tools/png.c`);
      `tools/arsc.c` writes the resource table for an adaptive icon.
- [x] **JNI helpers with no Java code** (`<jni.h>`, `runtime/jni.c`): toasts, vibration, the
      clipboard, opening a URL, the real window insets, the character a key types, and the
      on-screen keyboard with full Unicode text (through a hidden `EditText`).
- [x] **Networking**: sockets, `getaddrinfo`, `poll` and threads in the platform headers, and
      `capk_http_get` (`runtime/net.c`): plain HTTP on a worker thread, answered on the main
      thread.
- [x] **UI helpers** (`runtime/ui.c`): boxes, rows of cells, buttons, wrapped UTF-8 text; the
      apps use them instead of their own copies.
- [x] **Testing on a device**: `make -C tests device` installs and uses each app on Waydroid
      (or a phone), checking screenshots and logs, restarts included.
- [ ] **Light and dark mode**: a theme the runtime knows, light or dark, following the
      system's dark mode (`AConfiguration_getUiModeNight`, which devinfo already shows) with a
      toggle in each app to override it. The runtime sets the status and navigation bar icons to
      match (`WindowInsetsController.setSystemBarsAppearance` on API 30+,
      `setSystemUiVisibility` before), and apps draw with the theme's colors. Today the bar
      icons are always light, so timer and calc paint a dark strip under the status bar.
- [x] **The safe area as a box**: `capk_safe(a)`, the screen inside the insets, with
      `capk_inset` for a margin. timer, pad, fetch, devinfo, calc and snake use it in place of
      the same four sums; paint, keys, hello and bounce now keep their buttons and text out of
      a side cutout in landscape too.
- [ ] **Loading a saved struct**: one call for `capk_load` + size check + magic number +
      copy, which timer and calc both write out. Worth it once a third app needs it.
- [ ] **Audio input**: recording through AAudio, with an example.
- [ ] **The AAudio tuner on the phone**: check that `runtime/audio.c`'s buffer sizing (one burst,
      growing on underruns) behaves on the phone's MMAP path.
- [ ] **TLS for https** in `capk_http_get`: a large job without a TLS library.
- [ ] **Device tests for rotation**: each app redrawn and usable after turning the screen.
- [ ] **Device tests for sound**: record Waydroid's null sink and check the pitch.
- [ ] **A monochrome icon layer**, maybe, for Android 13's themed icons.
- [ ] **EGL/GLES**, maybe: GPU drawing for apps the software canvas is too slow for.
- [ ] **The camera**, maybe (`libcamera2ndk`).
- [ ] **TrueType text**, maybe, beside the 5x7 font.
- [ ] **Image decoding**, maybe, with `AImageDecoder` (API 30): PNG, JPEG, WebP or GIF from an
      asset, a file or the network, and a canvas call to draw the pixels, scaled and blended.

## Example apps
- [x] **paint**: finger painting with several fingers, smooth strokes from historical points,
      saved between runs, palette loaded from an asset
- [x] **tilt**: marbles that roll toward the low side of the phone (accelerometer; drag to
      tilt without one)
- [x] **keys**: on-screen piano and synthesizer (AAudio, multi-touch, hardware keyboard)
- [x] **pad**: a scratch pad for text, showing the JNI helpers
- [x] **fetch**: fetches an http:// address and shows the response
- [x] **devinfo**: the device, screen and configuration (`AConfiguration`), ABI, CPUs, memory,
      kernel and sensors
- [x] **timer**: a stopwatch and a countdown; timerfd on the looper, state in a file.
      Done since: notifications with a running clock (a status bar chip on Android 16+), and
      a ring in the background, by an alarm that thaws the frozen app and an alert
      notification. Not possible without Java code: ringing once Android killed the app
- [x] **snake**: a snake game with smooth movement, swipes, a pad and the keyboard, a timed
      bonus, and the game and best score saved
- [x] **calc**: DEC (floating point), HEX and BIN (8 to 64 bits) with bitwise operators;
      expressions, a history, conversions, a hardware keyboard
