# TODO

Ideas for capk, roughly in order of usefulness. Each new feature should get a small example app.

## Next
Nothing for now.

Later, if wanted:
- **Shaping**: right-to-left text and Arabic's joined letters first, with the cursor in lines of both
  directions; then Hindi and the other Indic scripts. Until then their characters are boxes.
- **NFC**: reads and writes tags. As Bluetooth LE, but much smaller; needs some tags to test with.

Perhaps, for fun: a live wallpaper, an on-screen keyboard. Not planned: Vulkan (GLES 3 is enough for
these apps), and more games or sensor apps, which would mostly repeat what is there.

## Features
- [x] **Sending over HTTP**: `capk_http_send`, with any method, headers of the app's own, a body or a form's fields
      and files. `apps/fetch` has POST.
- [x] **Going on in the background**, for any app: `capk_background` (`STAY := 1`). term's programs run on when it
      is left, until the last one has ended.
- [x] **Several shells in term**, with a row of tabs that names what runs in each.
- [x] **Playlists in music**: made, named, filled from all songs with a search or from the player, changed while they
      play, and put in order by dragging.
- [x] **Finding in music**: FIND shows the songs with each word typed in their title, artist or album; one picked
      there plays, and then the others found. `capk_find` takes letters without their accents, too.
- [x] **Finding in notes**: FIND over the list shows the notes that hold what is typed, each with the line it is
      in, and opens them there (`capk_find`, which read's search shares).
- [x] **Chinese, Japanese and Korean**, Thai, arrows and signs: what a text's font lacks comes from the
      phone's other fonts, PostScript outlines included (`runtime/cff.c`), and lines end where there are no
      spaces. Not done: vertical text, a book's own language (the phone's decides which shapes a
      character shared by Chinese and Japanese has).
- [x] **Color emoji** in all TrueType text (notes, read, term and the rest), from the phone's own font:
      `runtime/emoji.c`, with sequences as one picture (skin tones, families, flags), which the cursor and
      backspace take as one character. Not done: emoji in the 5x7 font's texts, labels and buttons.
- [x] **PDFs read out**: a screen reader finds a PDF's paragraphs in `read`, column by column (Android 15 and
      later): `capk_pdf_read`, and `apps/read/paragraphs.c`. Not done: headings, tables and links as such,
      which PdfRenderer does not tell of; text in a scan.
- [x] **Screen readers**: TalkBack finds and works every app's buttons, texts, lists, sliders and text
      fields. The runtime notes what is drawn; `capk_access` names the rest (`runtime/access.c`).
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
- [x] **Light and dark mode**: `a->dark` follows the system's dark mode, unless the app's
      override (`capk_set_theme`, kept in a file) says LIGHT or DARK; every app has a light and
      a dark palette and a theme button (`capk_theme_button`: AUTO, LIGHT, DARK). The runtime
      gives the status and navigation bars dark icons over a light theme
      (`WindowInsetsController.setSystemBarsAppearance`), and `uiMode` in the manifests lets a
      change of the system's setting arrive without restarting the activity.
- [x] **The safe area as a box**: `capk_safe(a)`, the screen inside the insets, with
      `capk_inset` for a margin. timer, pad, fetch, devinfo, calc and snake use it in place of
      the same four sums; paint, keys, hello and bounce now keep their buttons and text out of
      a side cutout in landscape too.
- [x] **Loading a saved struct**: `capk_load_into` reads a struct saved with `capk_save` back,
      if the file is its size; timer, calc and snake use it.
- [x] **Audio input**: `capk_audio_record`, an AAudio input stream beside the output one,
      asking for `RECORD_AUDIO` and opening when it is granted; `apps/tuner` is the example.
- [x] **AAudio buffer sizing on the phone**: `runtime/audio.c`'s sizing (one burst, growing
      on underruns) checked on a Pixel 8's MMAP path: 96 frames (2 ms) and no underruns, over
      8 starts, 20 s of sliding notes, and with every core kept busy (AAudio's callback thread
      is real-time). It grows only under Waydroid, 960 to 1080 frames after one underrun.
- [x] **TLS for https** in `capk_http_get`, through Android's own TLS: Java's SSLSocket by
      JNI, from net.c's worker thread, with the system's CAs and the default hostname check.
      capk's C still makes the request and reads the response; fetch follows redirects to
      https and shows the TLS version. Later, if wanted: HTTP/1.1 keep-alive
- [x] **Device tests for rotation**: each app turned to landscape and back, redrawn in the
      same process with its buttons in the safe area and the theme button working. It found
      that `activity->assetManager` keeps the configuration of the start (devinfo said
      PORTRAIT when turned): the runtime now keeps `a->config` current. hello sized its text
      from the width and drew its theme button off the screen in landscape.
- [x] **Device tests for sound**: keys' lowest white key recorded from a null sink in
      Waydroid's PulseAudio daemon; the pitch must be a C.
- [x] **A monochrome icon layer** for Android 13's themed icons: `app_icon_mono()` beside
      `app_icon()`, or `icon_mono.png`, and every app has one. Checked on Waydroid's
      Launcher3, which themes home screen icons but not the app list.
- [x] **EGL/GLES**: GPU drawing for apps the software canvas is too slow for. `capk_gl` sets
      up EGL and a GLES 3 context on the window and calls the app's scene each frame, then
      lays `app_draw`'s canvas over it as a texture, uploading only the rows that changed.
      The headers are all of EGL 1.5 and GLES 3.0, checked against Khronos's. `apps/gltests`
      shows it. Could come later: GLES 3.1 and 3.2 (compute shaders), extensions (gl2ext.h),
      multisampling, and Vulkan.
- [x] **The camera** (`libcamera2ndk`, with `AImageReader` from `libmediandk`):
      `capk_camera_start` streams YUV frames, turned into RGB and upright on the reader's own
      thread, and `capk_camera_photo` takes a JPEG at the largest size whose shape the frames
      share. `apps/camera` saves photos to DCIM/capk, and `capk_media_scan` puts them in the
      gallery. Waydroid's webcam HAL cannot fill an image reader's buffers (YUV fails to map,
      JPEG arrives cut off after 16 KiB), so there the app says the camera failed.
- [x] **TrueType text**, beside the 5x7 font, which stays the one for the UI: `capk_font_*`
      reads TrueType outlines itself and fills them anti-aliased, from the phone's fonts
      (libandroid's font matcher) or the app's own. `apps/fonts` shows it.
      Could come later: kerning (GPOS), a variable font's other weights (gvar) and shaping
      (Arabic, Indic).
- [x] **Image decoding** with `AImageDecoder` (API 30): `capk_image_decode` from bytes (an
      asset, a file or an http body) into a canvas, and `capk_image_draw`, scaled (bilinear)
      and blended. `apps/view` shows four samples; fetch shows image responses.
- [x] **Animated GIF and WebP**: the minimum is now API 31 (Android 12), for
      AImageDecoder_advanceFrame. `capk_anim_open` and `capk_anim_frame` play one, each frame
      decoded in place when it is due, a timerfd asking for the redraw. view's GIF plays.
- [x] **Opening the user's images**: view's OPEN browses shared storage with `opendir` and
      `readdir`, after `capk_permission` gets the photos permission, and `capk_load` reads
      a full path. The system's file picker would need Java to get its answer back
      (`onActivityResult`), so view draws its own browser.

- [x] **Weather**: `apps/weather`, with a widget that `capk_job` keeps up to date (`JOB := 1`, Android's
      `JobScheduler`), and `capk_location_once` for about where the phone is (`LOCATION := once`). Later, if
      wanted: keep-alive in `capk_http_get`, which it did without.
- [x] **Bluetooth LE**: `capk_ble_scan`, `capk_ble_connect`, `capk_ble_read` and `capk_ble_listen`, by three
      classes from `tools/mkdex.c` (`BLE := 1`), and `apps/blue`, which shows what is near and reads its values.
      Not done: writing values, and more than one device at once.
- [x] **A terminal**: `apps/term` runs `/system/bin/sh` on a pty, with an emulator of xterm's that is a file of
      its own (`vt.c`). `platform/` has what it takes to start a program: `fork`, `execve`, the pty's functions,
      `termios.h`, `signal.h`; and `capk_font_has` says if a font has a character.
- [x] **Video in camera**: `capk_camera_video` and `capk_camera_record`. The camera draws into the window of an
      H.264 encoder (`AMediaCodec`), and `runtime/mp4.c` writes the file: `AMediaMuxer`'s would be lost if the
      app is ended. Android's AAC encoder has 2048 samples before the sound, which the file says to skip.
      Not done: a light, zoom, a hold, 4K, H.265, photos while it records, recording on in the background.
- [x] **A recorder** of voice memos, which records on in the background: `capk_encode_...` makes AAC of the
      microphone's sound, `capk_encode_m4a` an M4A file, and `capk_record_background` is a foreground
      service from `tools/mkdex.c` (`RECORD := 1`), which shares its code with the location's.
      Not done: playing with the screen off, cutting a memo, a hold when a call comes.
- [x] **The share sheet**, both ways: `capk_share_text` and `capk_share_file` send, `capk_opened_text`
      and `capk_opened_file` take what other apps send. A private file goes through `capk.Share`, a
      `ContentProvider` from `tools/mkdex.c` (`SHARE := 1`), and `capk_image_save` makes a PNG. notes,
      view, scan, camera and track share; notes, view and scan take. The sheet needs the file in the
      intent's ClipData too: Android 17 no longer puts it there from the extra.
      Not done: several files at once (`SEND_MULTIPLE`), pictures in notes.
- [x] **A home screen widget**: `capk_widget` draws one on a canvas, as many sizes and themes as the
      launcher may show, with places to tap that reach the app while it stays closed; notes has one.
      `WIDGET := 1` adds a receiver from `tools/mkdex.c`, two layouts and the widget's description.
      Not done: a list that scrolls (it takes a service class), more than one kind of widget in an
      app, a picture of it in the launcher's list of widgets

## Example apps
- [x] **hello**: the screen size, the last touch and a tap counter kept across a restart; a
      theme button for the system's mode, light or dark
- [x] **bounce**: balls under gravity, driven by vsync (`capk_animate`); tap to add one, drag to
      fling, and the frame rate and drawing time shown
- [x] **paint**: finger painting with several fingers, smooth strokes from historical points,
      saved between runs, palette loaded from an asset
- [x] **tilt**: marbles that roll toward the low side of the phone (accelerometer; drag to
      tilt without one)
- [x] **keys**: on-screen piano and synthesizer (AAudio, multi-touch, hardware keyboard)
- [x] **pad**: a scratch pad for text, showing the JNI helpers
- [x] **fetch**: fetches an http:// address and shows the response
- [x] **devinfo**: the device, screen and configuration (`AConfiguration`), ABI, CPUs, memory,
      kernel and sensors
- [x] **timer**: a stopwatch, a countdown of up to 99 hours, and an alarm for a time of day
      on a chosen day, with snooze; timerfd on the looper, state in a file.
      Done since: notifications with a running clock (a status bar chip on Android 16+), and
      a ring in the background, by an alarm that thaws the frozen app and an alert
      notification; and once Android killed the app, or it was swiped off the recents, by a
      receiver class that the alarm starts (`tools/mkdex.c`, `WAKE := 1`). A reboot starts it
      too, to set the alarm again
- [x] **snake**: a snake game with smooth movement, swipes, a pad and the keyboard, a timed
      bonus, and the game and best score saved
- [x] **calc**: DEC (floating point), HEX and BIN (8 to 64 bits) with bitwise operators;
      expressions, a history, conversions, a hardware keyboard
- [x] **tuner**: the note the microphone hears and how many cents off it is, with the level
      and the waveform (`capk_audio_record`, pitch by McLeod's method)
- [x] **view**: an image viewer for JPEG, PNG, WebP and GIF, animations included; opens images
      from shared storage, with previews in its browser, zooms with two fingers, a double tap, a wheel or the keys
- [x] **camera**: the live picture and photos, saved to shared storage for the gallery; front
      and back cameras, the last photo shown small and whole
- [x] **fonts**: text in the phone's own fonts, sans, serif and mono, from 8 to 72dp, with
      samples in several scripts and the user's own text typed in
- [x] **gltests**: GPU scenes behind 5x7 bars: a fountain of up to 200000 particles, worked
      out in the vertex shader, with bursts where tapped; and a lit torus, cube or trefoil
      knot that turns by itself or with a drag, drawn with 4x multisampling. More scenes can
      come as tabs
- [x] **notes**: notes and todo lists in plain text, with boxes to tick, a cursor placed by a
      tap, undo for a deleted note, all in one file saved as it is typed.
      Done since: a home screen widget with the note edited last, whose todos can be ticked there.
      Not done: a widget for a chosen note
- [x] **read**: a reader for PDF (Android's PdfRenderer) and EPUB (zip, XHTML, CSS and page layout
      in C), with a library, contents, bookmarks, search, and "Open with".
      Not done: a PDF's outline and passwords, selecting a book's text, covers, an EPUB's own fonts, SVG
      and tables
- [x] **share**: serves a page on the Wi-Fi while it is open, so that a browser on a PC can
      download files from the phone and upload to it, with a code shown on the phone to get in.
      Shows a server: listening sockets and several clients at once.
      Not done: a whole folder as one zip, https
- [x] **scan**: reads QR codes and barcodes live, and opens or copies what they say; draws QR
      codes too (`runtime/qr.c`), as share now does for its address. Shows work on the camera's
      frames. Not done: the camera's light, for the dark; ITF, Data Matrix, PDF417
- [x] **music**: plays MP3, FLAC, Ogg, M4A and WAV files, one after another without a gap, with
      covers, a seek bar and a spectrum. Shows compressed audio decoded by Android's codecs
      (`capk_decode_open`, on `AMediaExtractor` and `AMediaCodec`).
      Done since: it plays on in the background and with the screen off, with the system's
      player in the notifications and on the lock screen, and makes way for calls and other
      players (`capk_media`, with three classes from `tools/mkdex.c`, `PLAY := 1`).
- [x] **video**: plays the phone's videos over the whole screen, with a list that shows a picture of
      each, a seek bar that shows where it goes, and the place where each was left. Shows the codec's
      pictures drawn by the GPU without a copy (`capk_video_open`, on `AImageReader` and
      `AHardwareBuffer`), in step with the sound.
      Not done: subtitles, other speeds, a choice of sound tracks, picture in picture
- [x] **compass**: a compass that also works upright, a spirit level for lying and standing, and the
      air pressure with the height and a graph, where there is a sensor for it. Shows several sensors
      at once, on a turned screen (`capk_rotation`).
      Not done: true north (it takes the place on the earth), the pressure while the app is closed
- [x] **track**: records the way one goes as a GPX file, with the screen off too, and shows it from above.
      Shows Android's location API, which is Java only and calls back (`capk_location_start`, with three
      classes from `tools/mkdex.c`, `LOCATION := 1`), and a service that keeps it going
      (`capk_location_background`).
      Not done: a hold in a track, the meters climbed, sharing one
- [x] **noise**: white, pink and brown noise, rain, waves, a stream, wind and a fan, mixed with sliders, with
      a sleep timer. Shows sound that is worked out as it plays, with the screen off too (`capk_media`,
      `capk_audio_relaxed`).
      Not done: mixes kept under a name, an alarm that fades in
- [x] **maze**: a marble maze in 3D, of 99 levels, that leaning the phone rolls a lit marble through, past holes.
      Shows GL, the accelerometer, sound and vibration together, and light and shadow without shadow maps.
      Not done: a slower picture for GPUs that cannot keep up, levels for wide screens
