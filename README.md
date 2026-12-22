# capk: Android apps in plain C, built on the phone itself

No Java, no Kotlin, no Gradle, no SDK. An app is a `NativeActivity` whose code is
one C shared library, with a few small classes, written as bytecode without a compiler, for what
Android tells only to Java. Every APK step is a small C program:

| tool | what it replaces |
|---|---|
| `tools/axml.c` | aapt2's manifest compilation (text XML -> Android binary XML) |
| `tools/arsc.c` | aapt2's resource table (`resources.arsc`), for the launcher icon and a home screen widget |
| `tools/mkdex.c` | javac and d8, for the two classes that every app has (see "Screen readers" below) and the few it can need ("Waking the app", "Playing in the background", "A home screen widget", "Recording on in the background", "Where the phone is", "Work every so often" and "The share sheet" below) |
| `tools/mkicon.c` (+ `png.c`) | an image editor: draws the launcher icon with capk's renderer and saves a PNG |
| `tools/apkzip.c` | zip + zipalign (stored entries, `.so` 16 KiB-aligned) |
| `tools/apksign.c` (+ `sha256.c`, `rsa.c`) | apksigner (APK Signature Scheme v2, own SHA-256 and RSA) |
| `tools/stubgen.c` | the NDK's link-time stub libraries (`libc.so`, `libandroid.so`, ...) |
| `tools/mkkey.c` | keytool / `openssl req -x509` (RSA-2048 key + self-signed debug certificate) |
| `platform/include/` | the NDK sysroot headers: a small subset of Bionic + the NDK API + `jni.h`, written for capk |
| `runtime/` | android_native_app_glue + a software renderer, a 5x7 font, a TrueType rasterizer and GLES 3 drawing |

Nothing is downloaded: no NDK, no SDK. `platform/lib/*.syms` lists the symbols each system
library provides; `stubgen` turns each list into a stub `.so` that the linker resolves against,
and the phone's real libraries are used at run time. No `crtbegin`/`crtend` or compiler-rt
either: an app links only `libmain.so`'s own objects. The apps run on Android 12 (API 31) and
later.

The example apps `apps/hello` and `apps/bounce` (tap to add a ball, drag to fling one),
here running under Waydroid on an x86_64 desktop:

![hello](docs/hello.png) ![bounce](docs/bounce.png)

Every app has a light and a dark look. It follows the phone's dark mode, and the button with
the half-filled circle overrides it: AUTO, LIGHT, DARK. The screenshots show some apps in each.

`apps/paint` is finger painting with several fingers at once. It loads its colors from an
asset and saves the picture after every stroke.

![paint](docs/paint.png)

`apps/keys` is a polyphonic synthesizer with an on-screen piano: four waves, several
fingers at once, and sliding a finger changes its note. A hardware keyboard plays it too
(A W S E D F T G Y H U J K O L P; Z and X change the octave). Under Waydroid it needs a sound
server on the host (see "Sound" below).

![keys](docs/keys.png)

`apps/tilt` rolls marbles toward the low side of the phone with the accelerometer; they bounce
off the walls and each other, and a tap adds one. Waydroid has no sensors, so there a drag
away from the middle of the screen tilts the board.

![tilt](docs/tilt.png)

`apps/pad` is a scratch pad for text: tap it to type on the on-screen keyboard (what the
5x7 font lacks, such as accents, Chinese and emoji, is drawn in the phone's fonts), copy and paste, open the
text as a web address, or buzz. Each of those is a Java API, called from C through JNI.

![pad](docs/pad.png)

`apps/fetch` fetches an `http://` or `https://` address on a worker thread and shows the body
or the headers, scrolled by dragging, with the TLS version for https; an image body shows as
the picture, played if animated. It follows redirects, and OPEN hands the address to the
browser. GET at the top switches to POST, which sends what is typed in a second field, as a form
(`name=value&other=value`) or as JSON.

![fetch](docs/fetch.png)

`apps/devinfo` shows the device and the window: model, Android version, screen size in pixels
and dp, density, orientation, locale, dark mode, input devices (`AConfiguration`), the ABI
this build runs as, CPUs, memory, kernel, and the sensor list. Turn the phone or switch dark
mode and it updates at once; drag to scroll.

![devinfo](docs/devinfo.png)

`apps/timer` is a stopwatch with laps, a countdown timer of up to 99 hours, and an alarm for
a time of day on a chosen day, with SNOOZE. The timer and the alarm beep, vibrate and flash
when they go off. Each countdown's end is a `timerfd` on the main thread's `ALooper`, so it
fires whether or not anything is drawing. Times are `CLOCK_BOOTTIME` instants saved to a file
at each change: a running stopwatch, timer or alarm keeps going while the app is closed or
killed, and through the phone's sleep; the alarm is kept as the wall-clock time it is for, so
it also survives a reboot. Away from the app, each running clock shows as a notification
whose clock the system keeps going, as a status bar chip on Android 16+. When a countdown
ends in the background, an alert notification rings; on the lock screen it opens the app. That
works with the app swiped off the recents too: the system's alarm starts it again.

![timer](docs/timer.png)

![the timer in the status bar](docs/timer-chip.png)

`apps/calc` is a calculator in decimal, hexadecimal and binary. You type an expression, with
the usual precedence and parentheses, and its value shows as you type; = keeps it in a
history, where a tap brings a value back. DEC is floating point (doubles, with `^`, `SQRT`,
`%` and `PI`). HEX and BIN are integers of 8 to 64 bits in two's complement, wrapping as a
CPU does, with AND, OR, XOR, NOT, MOD and shifts. Under the value are its DEC, HEX and BIN
forms; tap one to copy it. A hardware keyboard works too, with Ctrl+C and Ctrl+V.

![calc](docs/calc.png)

`apps/snake` is a snake game on a 17x17 board. The snake grows with each bite and speeds up,
and every fifth bite brings a gold bonus, worth 5, for a few seconds. A wall or the snake's own
body ends the game. Swipe anywhere to turn, or use the pad under the board, the arrow keys or
WASD; a tap pauses. The snake moves smoothly between cells, drawn fresh at each frame by
`capk_animate`, which runs only while a game does. The game in progress and the best score
are kept in a file.

![snake](docs/snake.png)

`apps/tuner` listens through the microphone (`capk_audio_record`) and shows the note it hears,
how many cents sharp or flat it is, the level and the waveform. It finds the pitch, 50 to 1400
Hz, with the normalized square difference function (McLeod's method), each frame on the newest
2048 samples; `tests/tuner_test.c` checks it with sines, sawtooth and square waves, noise and
silence. The first start asks for the microphone; if refused, it says so and shows an ALLOW button.

![tuner](docs/tuner.png)

`apps/view` is an image viewer. Its four pictures, a JPEG, a PNG, a WebP and an animated GIF,
are assets that Android's own decoder reads (`capk_anim_open`, which plays the GIF). The app
draws them scaled and blended over a checkerboard that shows through where they are
see-through. An image starts fitted to the screen. Two fingers, a double tap, a mouse wheel or
+ and - zoom it, and a drag moves it. PREV and NEXT, or a swipe while it fits, go to the
others. OPEN browses the phone's shared storage (DCIM, Pictures, Download ...) for more,
after asking for the photos permission, with a small preview of each image: an image tapped
there opens, and PREV and NEXT then go through its folder. SHARE sends the image to another app, and
one that another app shares with this one, or opens with it, is shown.

![view](docs/view.png)

`apps/camera` shows the camera's live picture and takes photos and videos, saved in `DCIM/capk` in shared
storage, where the gallery finds them. PHOTO / VIDEO at the top says which. The round shutter, a volume key
or a hardware camera key takes a photo, or starts and stops a video; the button beside it goes between the
cameras (BACK, FRONT). The last photo or video shows small on the other side, and a tap on it shows it whole,
to SHARE, or to PLAY in the phone's video app. The front camera's picture is mirrored, as a mirror would
show it, and what it takes is not. The first start asks for the camera; if refused, an ALLOW button.
- A video is 1920x1080 at 30 pictures a second, H.264 and AAC in an MP4 file, about 120 MB a minute. The first
  change to VIDEO asks for the microphone; without it, videos have no sound.
- Leaving the app ends a video and saves it. If the app is ended in the middle of one, the next start saves
  what there is.
- Waydroid passes a desktop webcam through, but its camera HAL cannot fill the frames an app reads, so there
  the app says the camera failed.
- Not done: a light, zoom, a hold in a video, 4K, photos while a video is recorded.

Here on a Pixel 8, before it had videos:

![camera](docs/camera.png)

`apps/fonts` shows text in the phone's own fonts, drawn by capk's TrueType rasterizer: lower
case, accents, Greek and Cyrillic, Chinese, Japanese, Korean and emoji. SANS, SERIF and MONO pick the font, - and + its size, and
TYPE (or a tap on the page) brings up the keyboard, to see your own text in it. Its buttons
stay in the 5x7 font, as in every capk app:

![fonts](docs/fonts.png)

`apps/gltests` draws with the GPU (OpenGL ES 3), one scene at a time, behind bars still drawn
by the CPU in the 5x7 font. PARTICLES is a fountain, worked out by the vertex shader from each
point's index and the time, with nothing uploaded per frame. LESS and MORE go from 1000 to
200000 particles, and a tap starts a burst there; on a Pixel 8, all 200000 draw at 60 fps.
SHAPES is a torus, a cube or a trefoil knot, lit in each pixel and turning; a drag turns it,
STOP holds it still. It draws into a 4x multisampled framebuffer, for smooth edges:

![gltests](docs/gltests.png)

`apps/notes` keeps notes and todo lists. Each has a title and plain text; a line starting with `[ ]` or
`[x]` is a todo, shown with a box that a tap ticks, so one note can hold both. TODO gives the
cursor's line a box or takes it away, and Enter in a list starts the next todo. The list of
notes has the last edited first, with how much of each is done and what comes next. FIND shows
only the notes with what is typed there, in either case, and the line it is in; a note opened from
there is at that place, with every such place marked. DELETE can
be undone until another note is opened. The text is in the phone's own font, wrapped, with a
cursor placed by a tap and text selected by a long press (as in every app here that is typed
into), and everything is saved as it is typed, in one file. SHARE sends a note to another app, and
text that another app shares, such as a web page's address, becomes a note:

![notes](docs/notes.png)

Its home screen widget shows the note edited last. A tap on a box there ticks the todo without
opening the app, and a tap anywhere else opens it. + WIDGET in the list of notes adds one, until
there is one:

![notes' widget, dark and light](docs/notes-widget.png)

`apps/read` reads PDF and EPUB books. Its library lists those on the phone, the ones being read
first, once it may see all files (ALLOW FILES opens that page of the Settings); without that, it
opens books that another app hands it, such as Files, and keeps a copy. A tap in the middle of a
book brings up the bars: contents, search, bookmarks, a slider, settings. Each book opens where it
was left.
- Android draws the PDFs (`PdfRenderer`): one long scroll or single pages, zoomed with two
  fingers or a double tap, and inverted for the night. The zoom stays from page to page, and
  from one day to the next: a swipe past a page's edge, or a tap at the side, turns it.
- EPUB is read in C, from the zip to the lines on the page: a tap at the side or a swipe turns
  it, the text is serif or sans in any size, with three margins, on light, sepia or dark paper,
  and links and footnotes work, with Back to return.
- A screen reader gets a PDF's text too, on Android 15 and later, though a page is drawn as a picture. A PDF has
  no paragraphs, only lines and where they are, so `paragraphs.c` puts them together from how far apart, how long
  and how far in they are. Each is then a text at its place on the page, read column by column.
- Not done: for PDF, the chapter list, files with a password, and search before Android 15. For
  EPUB, copy-protected books, the book's own fonts, SVG, tables (each cell becomes a paragraph),
  and the scripts `capk_font` does not draw. For both, selecting text and covers in the library.

![read](docs/read.png)

`apps/share` puts the phone's files in a browser on the same Wi-Fi, with nothing to install
there. While it is open it shows an address and a six-digit code; the page at that address asks
for the code, then lists the phone's folders, downloads files, and uploads those picked or
dropped on it, with their progress on both screens. ALLOW FILES opens the Settings page that
lets it see every file; without that, uploads still work, and only those show. The address is also
there as a QR code, for another phone.
- The server is in C (`server.c`): one thread that serves any number of browsers at once with
  `poll`. Files go out with `sendfile`, by ranges too, so a video can be skipped through and a broken
  download taken up again. On a Pixel 8 over Wi-Fi, 400 MB went at about 145 MB/s each way.
- An upload never replaces a file: the next one is `name (1).jpg`. It is hidden until it is whole.
- NEW CODE shuts out everybody who was in. Five wrong codes in a row make everyone wait half a
  minute. It listens on the Wi-Fi's (or the hotspot's) address only, not on the mobile network.
- It is plain HTTP: someone who can listen in on the Wi-Fi can read what goes over it, the code
  too. Use it on a network you trust.
- It serves only while it is open: the screen stays on, and a few seconds after you leave the app
  the server stops.

![share](docs/share.png)

`apps/scan` reads QR codes and barcodes: the camera's picture, with the codes in it outlined, and
what one of them says. OPEN hands an address to the browser (or a phone number, a place ...), COPY
copies the text, or the password of a Wi-Fi code, and a tap on another code reads that one. MAKE
draws the QR code of any text. SHARE sends what a code says to another app, or in MAKE the code as a
picture. A picture opened with the app or shared with it, such as a screenshot, is read too, and text
shared with it becomes a code.
- It reads QR codes of every size, turned, tilted, mirrored or light on dark, and the barcodes
  EAN-13, EAN-8, UPC-A, UPC-E, Code 128 and Code 39, several at once. It is all C, on a thread of
  its own (`find.c`, `qrread.c`, `bars.c`); a picture with three codes took a Pixel 8 about 30 ms.
- It opens nothing by itself: it shows the whole address first, and has an OPEN button only for
  web, mail, phone, message and map addresses.
- Not done: the light, other kinds (Data Matrix, Aztec, PDF417, ITF), Japanese in a QR code's own
  mode for it, and joining the Wi-Fi network that a code names.

![scan](docs/scan.png)

`apps/music` plays the MP3, FLAC, Ogg Vorbis, Opus, M4A and WAV files on the phone. The list is by
title, artist or album, and FIND shows the songs that have each word typed in one of these; one
picked there plays, and then the others found. LISTS has the playlists: ADD shows all songs to tick,
with the same search, and EDIT renames one, takes songs out and moves them by their handles; + LIST
puts the song that plays in one. The song that plays has its cover, a spectrum, a bar to move in it, and
SHUFFLE and REPEAT. The next song follows without a gap. A song opened from another app, such as
Files, plays too, and a headset's or a keyboard's keys work. It plays on when you leave the app,
close it or turn the screen off, with the system's own player (cover, buttons and a seek bar) in
the notifications and on the lock screen.
- Android's codecs decode (`capk_decode_open`). One thread decodes ahead into a ring of 1.4
  seconds of sound that the audio callback plays from, with no locks (`player.c`); a pause or a jump
  fades within a few milliseconds, so that it does not click.
- The tags and covers are read in C (`tags.c`), and kept in a file with the size and date of each
  song's, so that only new files are read at the next start.
- It asks for access to music only (`READ_MEDIA_AUDIO`). When it starts to play, other players
  pause, and it pauses for them, for a call (and goes on after it) and when headphones are
  unplugged; it gets quieter while directions are spoken (`capk_media`).
- Held for ten minutes, or swiped off the recents while held, it lets go of the notification.
- A playlist (`playlists.c`) keeps songs by their files' paths. One whose file is gone is out of sight,
  and back when the file is; one renamed or moved has to be added again.
- Not done: starting from a headset's key when the app is not running.

![music](docs/music.png)

`apps/video` plays the videos on the phone: MP4, WebM, Matroska and whatever else Android has a
codec for. The list shows a picture from each, its length, and how much of it was seen. A video plays
over the whole screen, where it was left the last time; a tap shows the buttons, two taps on the left or
right third of the screen go 10 seconds back or on. FILL crops it to the screen's shape, and TURN lies
the screen down when the phone is kept upright. One opened from another app plays too.
- The pictures go from the codec to the GPU without being copied, and without Java
  (`capk_video`, below). A Pixel 8 plays 4K at 60 pictures a second, and skipped 5 of 929.
- The sound is the clock. It is the music app's `player.c`; each picture drawn is the one for the
  sound that is heard then, some 150 ms after it was written.
- While a finger moves on the seek bar, it shows the nearest picture that can be decoded by itself,
  then those up to the finger's place.
- It holds when you leave it, and asks for access to videos only (`READ_MEDIA_VIDEO`).
- Not done: subtitles, other speeds, a choice between several sound tracks, playing in a small window.

![video](docs/video.png)

`apps/compass` shows where north is, what is level, and the air pressure. COMPASS turns a dial; held
upright, it shows where the phone's back points. LEVEL is a round bubble while the phone lies, and a
glass of liquid while it stands on any edge. AIR has the pressure, the height it stands for and the last
five minutes of it, on a phone with a barometer. One button marks the bearing, the attitude or the
height as it is now, and the app then tells how far from it you are.
- The dial follows Android's rotation vector, made of the magnetometer, the accelerometer and the
  gyroscope; the magnetometer itself, read beside it, tells when a magnet or iron spoils the bearing.
- The height is worked out from the pressure at sea level, which changes with the weather: set it with
  - and + (a weather report has it). A difference in height, such as a climb since the mark, needs none
  of that.
- A phone's accelerometer may be off by half a degree: SET ZERO on something known to be level.
- It shows magnetic north. Not done: true north, which takes the place on the earth.

![compass](docs/compass.png)

`apps/track` records the way you go, by GPS, and goes on with the screen off and the app closed. It shows
the track from above over a grid, with the distance, the time, the speed and the altitude, in km or
miles. TRACKS lists the earlier ones.
- A track is a GPX file in `Documents/capk`, for a computer or another app. It is whole after every
  place that is added, so a phone that runs out of battery loses nothing.
- A place is added only once you moved by more than the GPS may be off, and by 5 m: a phone that lies
  still would seem to walk about otherwise.
- SHARE sends a track to another app, from its page.
- MAPS shows where you are in the phone's map app. `track` has no map of its own, and no network.
- It lists only its own files: Android hides those of other apps, and its own after it was uninstalled.
- Not done: a hold in a track, the meters climbed.

![track](docs/gps-track.png)

`apps/noise` makes noise to fall asleep to: white, pink and brown, rain, waves, a stream, wind and a fan.
Each has a slider, so they can be mixed. The sleep timer, from 15 minutes to 8 hours, makes it ever quieter
for its last five minutes and then stops it. It plays on with the screen off and the app closed, and the
system's player shows the timer as a song: its bar moves in it, the button for the song before starts it
anew, and the one for the next takes a longer one.
- Nothing is a recording that comes round again: `sounds.c` works each sound out from random numbers as it
  plays. Pink noise is white noise through poles and zeros by turns, evenly spaced to the ear; a stream is
  bubbles, each a short tone whose pitch rises; a gust of wind moves a filter.
- However many sounds play, together they are no louder than one alone can be.
- Held for less than ten minutes, as by a call, the timer goes on from where it was; after that it starts anew.
- With the screen off the app itself wakes once, when the timer ends. The sound of three at once takes about 7%
  of the smallest core of a Pixel 8, which stays at its lowest speeds.
- A phone's speaker has next to nothing of brown noise's deep half: it takes headphones or a larger speaker.
- Not done: mixes kept under a name, an alarm that fades in.

![noise](docs/noise.png)

`apps/recorder` records voice memos, and goes on with the screen off and the app closed. HOLD stops for a
while in the middle of one. A memo's page plays it: its waveform shows where something was said, and a finger
on it goes there. It can be shared, renamed and deleted.
- What is said goes straight into a file that can be played up to its last sound. If the battery runs out or
  Android ends the app, the next start makes a memo of that.
- A memo is an M4A file in `Recordings/capk`: AAC, 96 kbps, about 43 MB an hour. That of an hour is ready
  within a second of DONE.
- From two minutes on, the waveform comes from samples, a sixth of a second in each of its 240 parts, as Android's
  decoder would take six minutes for an hour of sound. So it takes at most about 13 s, and is drawn as it comes.
- A headset plugged in or out does not end a memo.
- It lists only its own files, as `track` does.
- Not done: playing with the screen off, cutting a memo, a hold when a call comes.

![recorder](docs/recorder.png)

`apps/term` is a terminal, with the phone's own shell in it (`/system/bin/sh`, mksh) and what Android has in
`/system/bin`: ls, grep, vi, top, ping and some 200 others. A tap brings up the keyboard, and below the text are
the keys that it lacks; CTRL and ALT go with the next key. A drag looks back over 3000 lines, or is the arrow keys
or the mouse's wheel in a program with a screen of its own. Two fingers, or A- and A+, change the size. A long
press picks a word, whose ends can then be moved, to copy it. + starts another shell, in the same folder.
- Up to 8 shells run at once. With more than one, a row of tabs says what runs in each, or its folder; a dot is on
  those that wrote something since. The cross ends a shell, and asks first if a program runs in it. On a keyboard,
  ctrl tab goes to the next, ctrl shift T starts one and ctrl shift W ends it.
- `vt.c` is the terminal itself, which knows neither the screen nor the shell: bytes go in, and a grid of cells
  comes out. It does what xterm does, as far as vi, less, tmux and the like ask for it: 256 colors and any
  other, the alternate screen, regions, wide characters, the mouse, pastes in brackets.
- Lines that wrapped are wrapped anew when the phone is turned or the size changes, also those above the screen.
- `shell.c` opens a pseudo-terminal for each shell and starts it, in the app's own folder. The shell reads
  `.shrc` there as it starts, which the app writes the first time, with a short prompt; change it as you like.
- Lines, blocks and braille are drawn by `glyphs.c`, so that they meet; the rest are the phone's fonts.
- The shell may do what the app may: read and write its own folder, and use the network. Android runs no program
  that an app wrote itself, so nothing can be installed; a script goes with `sh script`.
- Left while a program runs, it goes on, with a notification, until the last one has ended; also with the screen
  off, but for programs that have the screen to themselves, such as vi. With nothing in its shells it is frozen,
  as any app, and ends when Android needs the memory.
- Not done: accents put over a letter that comes before them
  (as macOS names files).

![term](docs/term.png)

`apps/blue` shows the Bluetooth LE devices around, the strongest signal first: what each seems to be, who made it,
and how strong it is. A tap opens one, with its signal over the last minute, which helps to find it, and what it
tells everybody. CONNECT then lists its values under their names, to be read or listened to: a battery, a pulse, a
temperature.
- `ble.c` turns the bytes into words, and knows nothing of Android. `names.c` has the numbers' names, from the
  Bluetooth SIG's lists: all the services and values, and some 130 of the makers.
- Only what a device says of itself is read without being asked for. Other values may make Android offer to pair
  the two, so they wait for READ or READ ALL.
- Most phones and watches change their address every few minutes, and are then a new device in the list.
- Bluetooth's own scan needs no location: Android leaves out the beacons in shops that would tell it.
- A keyboard, a mouse or a headset that is in use does not advertise, so it is not heard; one that is paired with
  the phone is in the list all the same.
- Not done: writing values, several devices at once, devices of the older Bluetooth without LE.

![blue](docs/blue.png)

`apps/weather` shows what it is like in a place now, the next 24 hours and the week, from
[Open-Meteo](https://open-meteo.com), which needs no key. The places are searched for by name; HERE takes where the
phone is. Its home screen widget has the last place picked, and is up to date without the app being opened.
- What is sent is the name searched for, or a place on two decimals, which is about 1 km. HERE asks Android only for
  the approximate place, rounds that before anything is saved or sent, and looks again only when it is pressed.
- `forecast.c` reads what comes, with a JSON reader of its own (`json.c`). It is fetched anew when it is a
  quarter of an hour old and the app is open, and about every hour while there is a widget.
- The forecast is kept, and it is for a week: with no connection the app and the widget go on with what was
  foreseen for the hour, and the app says how old it is.
- The skies are drawn from circles, lines and triangles (`sky.c`), so they are sharp at each size.
- Open-Meteo is free of charge for uses that are not commercial.

![weather](docs/weather.png)

![weather's widget, light and dark](docs/weather-widget.png)

`apps/maze` is a wooden marble maze in 3D: leaning the phone rolls a glass marble past the holes to a green cup.
There are 99 levels, which get larger and have more and more holes, and the best time of each is kept.
However the phone is held when a game starts is level, so it can be played lying down too. A tap pauses. A finger
moved over the board leans it as well, and so do the arrow keys, as Waydroid has no sensor.
- By day, in the light theme, the sun lights the board. In the dark the marble itself is the lamp, and its light
  stops at the walls.
- There are no shadow maps: all walls are of one height, so a texture with the distance to the nearest wall is
  enough for a ray of light to find its way between them (`scene.c`). It also gives the soft edges of the shadows
  and the round ones of the walls. The inside of a hole is worked out from the eye's ray.
- A level is made from its number, so it is the same on each phone. Holes lie at the ends of blind alleys, or
  against one wall of a straight piece, with room to get past along the other.
- The sounds are worked out as they play: wood that is knocked on, a marble that rolls, bells. The phone buzzes
  with the harder knocks.
- It draws only while something moves, at 60 frames a second on a Pixel 8.

![maze](docs/maze.png)

Each app draws its own launcher icon in C (`icon.c`), at build time:

![the launcher icons](docs/icons.png)

It also draws a one-color version for Android 13's themed icons, which the launcher tints to
match the wallpaper (here in Waydroid's colors):

![the themed launcher icons](docs/icons-themed.png)

## Repo layout
    apps/NAME/          one example app: Makefile, AndroidManifest.xml, main.c, icon.c (the
                        launcher icon); some have more sources or an assets/ directory
    runtime/            the C code compiled into the apps; capk.h is the API apps use
    platform/include/   the Android headers apps compile against
    platform/lib/       *.syms: the symbols each Android system library provides
    tools/              the host tools that make and sign an APK
    mk/                 make rules the apps share: app.mk, toolchain.mk (compiler, linker, ABIs)
    tests/              host tests, the APK checker and the on-device tests
    scripts/            pairing adb with a phone; setting up and running Waydroid
    bench/              RESULTS.md: build time, memory and size measurements; run.sh makes it
    docs/               the screenshots in this README
    TODO.md             feature ideas, done and still to do

Generated, and ignored by git: `bin/` (the built tools, the stub libraries and the compiled
runtime, which all apps share), `build/` in each app (its objects and APK) and in `tests/`, and
`keys/` (your signing key; see "Setup" below).

## What capk still depends on
| | what | needed for |
|---|---|---|
| host | a C99 compiler + linker: clang + lld, or GCC + GNU ld (the host tools also use POSIX.1-2008) | everything |
| host | the compiler's freestanding headers (`stddef.h`, `stdarg.h`, `stdbool.h`, `float.h`) | apps |
| host | `make`, `sh` and basic commands (`mkdir`, `rm`, `cp`) | everything |
| host | `adb` (optional: an APK can also be copied to the phone and tapped to install) | install / run |
| host | `pulseaudio` (optional; run only for Waydroid by `scripts/waydroid.sh`) | sound under Waydroid |
| host | `cmp`, `grep`, `sed`; `gcc -aux-info`; the compiler's ASan/UBSan runtime | `make check` only |
| phone | Android: `NativeActivity` (the OS's Java class that loads `libmain.so`), the system `libc` / `libandroid` / `liblog` (and `libaaudio` for sound, `libmediandk` for `apps/music` and `apps/video`, `libnativewindow` for the latter, `libjnigraphics` for images, `libz` for `apps/read`, `libcamera2ndk` and `libmediandk` for the camera, `libEGL` and `libGLESv3` for the GPU), and the package installer (verifies the signature) | running apps |

No NDK, SDK, Gradle, Java, Python or OpenSSL.

## Setup (one time)
    make                        # build tools
    make keys                   # keys/debug.{key,crt} with bin/mkkey (never overwrites)

Keep `keys/` (gitignored): Android only lets an installed app be updated by an APK signed with
the same key; a new key means `make uninstall` first.

Compiler: `clang` + `lld` if installed, else the **host GCC** + GNU ld (a native aarch64 or
x86_64 GCC targets the same ABI as Android). Only the compiler's freestanding headers
(`stddef.h`, `stdarg.h`, ...) are used besides `platform/include`.

ABIs: an APK carries `lib/arm64-v8a/libmain.so` (phones) and `lib/x86_64/libmain.so` (the
emulator, Waydroid and other x86_64 Android, which then need no ARM translation). clang builds
both; GCC builds only its host's. Pick with `ABIS`, e.g. `make ABIS=x86_64`.

To use more of Android's C API, declare it in a `platform/include` header and add the symbol to
the matching `platform/lib/*.syms`; `make check` fails if a declaration has no stub symbol, and
`make -C tests device-syms` (phone on adb) checks every listed symbol exists on the device.

## Build / install / run
    cd apps/hello
    make                        # -> build/hello.apk
    make install run log        # needs adb paired to the phone (scripts/adb-pair.sh)

`make apps` at the top builds every app, side by side, and `make apps/hello` just that one.

Builds run in parallel, one job per processor; `make -j1` runs one step at a time. The
runtime is compiled once, for all apps, into `bin/obj/`: `make clean` in an app keeps it, and
`make clean` at the top removes it.

Installing from the VM needs `adb` (`sudo apt install adb`). Pair once via
Settings > Developer options > Wireless debugging:

    scripts/adb-pair.sh pair HOST:PAIRPORT CODE
    scripts/adb-pair.sh connect HOST:PORT

## Run on an x86_64 Linux desktop (Waydroid)
The APK's `lib/x86_64/libmain.so` runs under [Waydroid](https://waydro.id) with no ARM
translation.

Once: install `waydroid`, then run the host setup. It checks the host and makes the changes
under "Faster boot" below, asking for the doas/sudo password once:

    make waydroid-setup

On the first start, approve adb in `waydroid show-full-ui`. After each boot, start the
system D-Bus and the `waydroid-container` service as root. Then:

    scripts/waydroid.sh start   # waits for Android, connects adb, prints ANDROID_SERIAL
    export ANDROID_SERIAL=...   # as printed (needed only if a phone is connected too)
    cd apps/hello && make install wrun log
    scripts/waydroid.sh stop

`make wrun` is `make run` plus a desktop window. With `waydroid prop set
persist.waydroid.multi_windows true` each app gets its own window (launch ~0.3 s), but
Android keeps it a freeform window with a 14 px shadow margin that hides the app's outer
14 px. With it `false`, apps run fullscreen, as on a phone, inside one Android window
(launch ~0.7 s). Either way `run` and `wrun` use the same intent, so they reuse one instance.

Android's lmkd needs PSI: on kernels built with `CONFIG_PSI_DEFAULT_DISABLED`, boot with
`psi=1` or Android stops seconds after starting.

Sound: Android in Waydroid plays through a PulseAudio socket that Waydroid bind-mounts from
the host. With `pulseaudio` installed, `scripts/waydroid.sh start` runs a daemon just for
Waydroid, on its own socket (`$XDG_RUNTIME_DIR/waydroid-pulse/`) and with only an ALSA output
and the socket loaded; `stop` ends it. Desktop programs keep using ALSA directly, and the
ALSA `default` device is shared through dmix. `WAYDROID_SOUND` picks the mode:
`alsa` (the default with pulseaudio; `WAYDROID_ALSA_DEVICE` picks another ALSA device), `null`
(a null sink: nothing plays, but `parec` can record what Android sent), or `none` (the default
without pulseaudio: a dead placeholder socket, which Waydroid needs to start). Changing the mode
needs a session restart. On Alpine, `pulseaudio` auto-installs `alsa-plugins-pulse`, which
makes PulseAudio ALSA's default device; to keep plain ALSA, block it with
`doas apk add '!alsa-plugins-pulse'`, and put `autospawn = no` in `~/.config/pulse/client.conf`
so programs that try PulseAudio first fall back to ALSA instead of starting a daemon.

Waydroid's microphone is that daemon's default source, at 16 kHz. With only the output loaded,
that is the output's monitor, which carries what Android itself plays; the tuner's device test
loads a `module-sine-source` there and sets it as the default, so Waydroid hears a known tone.
The host's own microphone could be loaded the same way (`module-alsa-source`).

Faster boot (`scripts/waydroid-setup.sh` does all of this; `-n` shows what it would change):
`scripts/waydroid.sh start` went from 12.6 s to ~3.5 s (Android 13 image, x86_64 desktop).
- `debug.sf.nobootanimation=1` in `/var/lib/waydroid/waydroid.cfg` `[properties]`: the
  LineageOS boot animation plays its whole ending before boot completes (~6 s).
- On kernels without legacy iptables (nftables only), Android's netd fails to set up its
  firewall and retries for ~4 s. A stand-in `iptables-restore` in Waydroid's overlay
  (`/var/lib/waydroid/overlay/system/bin/`) accepts the rules and applies nothing, which is
  also what the real one achieves there.
- `debug.stagefright.ccodec=4`: Waydroid's default (0) decodes the boot sounds through OMX,
  which crashed system_server or SystemUI on some of the faster boots; Codec2 does not.
  Other apps' video then decodes in software.
Properties take effect after `waydroid upgrade --offline`. Undo: remove the lines and rerun
it, and delete the two overlay files.

## Test (no phone needed)
    make check                  # everything below; all C, driven by tests/Makefile

- `tests/checkapk.c` verifies each APK: zip alignment and CRCs, the v2 signature (content digest
  recomputed, RSA signature checked, certificate key == signer key), the decoded binary manifest,
  and each ABI's ELF (machine matches its `lib/ABI/` directory, 16 KiB `PT_LOAD`s, exports
  `ANativeActivity_onCreate`, system-only deps), and `resources.arsc`, whose `res/` files must
  all be in the APK.
  Its parsers are separate from `tools/`; the SHA-256/RSA it shares are pinned by known-answer
  tests (`checkapk -k`, vectors from openssl).
- clean rebuilds, and the runtime compiled again, must be byte-identical; GCC also builds valid
  APKs when clang is the default
- `tests/gfx_test.c` runs `runtime/gfx.c` and `runtime/ui.c` on the host under ASan/UBSan
  (off-canvas drawing, UTF-8, cells, text wrapping, images scaled, blended and clipped)
- `tests/edit_test.c` runs `runtime/edit.c` on the host under ASan/UBSan: taps, long presses, the
  handles and the menu, keys, and what the on-screen keyboard changes
- `tests/access_test.c` runs `runtime/access.c` on the host under ASan/UBSan: what a screen reader
  finds of the frames drawn, in which order, what a menu hides, and that a button or a row keeps
  its id when the list moves; then frames drawn at random
- `tests/font_test.c` runs `runtime/font.c` on the host under ASan/UBSan, on a small TrueType
  font the test writes itself: the area each glyph covers (squares, a hole, circles of curves,
  composites), both cmap formats, metrics and wrapping; then the font cut short at every length
  and changed at random, which must be refused or drawn without a bad read
- `tests/emoji_test.c` runs `runtime/emoji.c` on the host under ASan/UBSan: what is one character,
  then color fonts the test writes itself, with each kind of paint, a PNG, ligatures and a skin
  tone, whole and damaged. If the host has Noto Color Emoji, a page of it is left in
  `tests/build/emoji/page.png`
- `tests/cff_test.c` runs `runtime/cff.c` on the host under ASan/UBSan, on CFF and CFF2 fonts the
  test writes itself: the same shapes drawn by each operator, with subroutines, hints and blends;
  the fonts damaged; then text that needs a second font, and where its lines end
- `tests/music_app_test.c` runs the screens of `apps/music` on the host under ASan/UBSan, with the
  library, the player and the keyboard faked: what FIND finds, the playlists,
  whole and damaged, and what plays after a song picked in either
- `tests/notes_test.c` runs all of `apps/notes/main.c` on the host under ASan/UBSan, with the files and
  the keyboard faked: what FIND finds and shows, and where a note opened from it is
- `tests/net_test.c` runs `runtime/net.c` on the host against a server in the test, on
  127.0.0.1: headers, bodies with 0 bytes, 1 MiB in pieces, bad addresses, failures; and
  https through a fake TLS layer, including a connection cut instead of closed (the end only
  if Content-Length is all there)
- `tests/share_test.c` runs `apps/share`'s server on the host under ASan/UBSan: the code and the
  cookie, lists, ranges, uploads (cut short, refused, the same name twice), paths that try to get
  out of the shared folder, large files both ways among 40 silent connections, and 4000 requests
  with bytes changed
- `tests/scan_test.c` checks `runtime/qr.c`'s QR codes against another encoder's, and runs
  `apps/scan`'s reading under ASan/UBSan: codes of every size, damaged ones, and pictures drawn as a
  camera would take them, turned, tilted, blurred, noisy and unevenly lit, with one code, three, or
  none, where it must find none
- `tests/compass_test.c` runs all of `apps/compass` under ASan/UBSan with the sensors faked: a phone
  held in known ways, on a screen turned each way, must give that bearing and that lean; and the marks,
  the smooth shapes' areas, and screens of five sizes, left in `tests/build/compass/`
- `tests/track_test.c` runs all of `apps/track` under ASan/UBSan with the GPS faked: 1200 m walked with a
  GPS's error must be that long, five minutes lying still 0 m, and the file whole at every moment; damaged
  files are read too, and its screens are left in `tests/build/track/`
- `tests/noise_test.c` measures `apps/noise`'s sounds, at three sample rates: white, pink and brown noise by the
  octave, how loud each is, and that nothing jumps when a sound goes on or off. It also runs the app, under
  ASan/UBSan, through nights on a faked clock; its screens are left in `tests/build/noise/`
- `tests/recorder_test.c` runs all of `apps/recorder` under ASan/UBSan and then TSan, with the microphone and the
  codecs faked: each sample said must be in the file, also over a hold, at a microphone's other rates, and when
  the phone is full or the app ended in the middle; its screens are left in `tests/build/recorder/`
- `tests/term_test.c` checks `apps/term`'s terminal under ASan/UBSan: what the screen shows after what programs
  write, what it answers, what each key sends, and noise; the text must stay the same through 150 changes of
  size. It also runs all of the app with a real shell, and leaves its screens in `tests/build/term/`
- `tests/blue_test.c` checks under ASan/UBSan what `apps/blue` makes of advertisements and values, whole, cut short
  and as noise. It also runs all of the app with Bluetooth faked, and leaves its screens in `tests/build/blue/`
- `tests/weather_test.c` checks under ASan/UBSan what `apps/weather` makes of forecasts, whole, cut off and with
  bytes changed. It also runs all of the app, its widget and its hourly job, with the network, the place and the
  clock faked, and leaves its screens in `tests/build/weather/`
- `tests/mp4_test.c` makes M4A files (`runtime/mp4.c`) of streams cut off at every byte. With ffmpeg on the
  build machine (`mp4_test.sh`), those of real ones must decode to the very samples of the stream, and films
  to the very pictures, turned each way, with a click in the sound within 4 ms of its time, though the sound's
  clock is wrong by a thousandth; also cut off, and on a full phone
- `tests/maze_test.c` steers a marble through all 99 levels of `apps/maze` as a careful player would, without a
  fall; shakes it at random for a quarter of an hour, when it must never be in a wall; measures the sounds; and runs
  the app with the sensor faked, held in five ways on a turned screen, under ASan/UBSan
- `tests/decode_test.c` runs `runtime/decode.c` under ASan/UBSan with the phone's codec faked: each
  sample that comes out, at other rates, from every sample format and after seeks, is compared with
  the one worked out
- `tests/music_test.c` runs `apps/music`'s tags, on files it makes and on damaged copies, its
  library, its spectrum, and its player, with a faked decoder and an audio thread, under ASan/UBSan
  and then TSan: no sample may be missing or extra between two songs, and no jump may click
- `tests/video_test.c` runs `runtime/video.c` under ASan/UBSan and then TSan, with the codec, the image
  reader and the GPU faked: which picture is drawn at each time, after any seek, and that every one is
  given back, also when it is closed at any moment
- `tests/epub_test.c` runs `apps/read`'s zip, XHTML, EPUB and page layout on books the test
  makes (`tests/books.h`), then on 745 damaged copies, which must be refused or read without a
  bad access. `epub_test -r FONT... -- BOOK...` reads books of yours and prints only counts
- `tests/read_test.c` runs the whole of `apps/read` on a screen in memory, with touches from the
  test and Android faked, `PdfRenderer` and a screen reader included; under ASan/UBSan, then TSan for its threads.
  Both need the DejaVu fonts (`FONTS=DIR`), and are skipped without them
- `tests/png_test.c` decodes what `tools/png.c` writes, with its own inflate, and compares
  every pixel
- `checkapk -t` corrupts hello.apk in memory 8 ways; each must be rejected for the right reason
- for each toolchain and ABI: every `platform/include` header compiles standalone
  (C99 `-Wpedantic -Werror`), its limits and types match the target (`tests/platform_abi.c`), and
  every function they declare links against the stubs; `EGL/egl.h` and `GLES3/gl3.h` must
  match Khronos's own headers (the same types, functions and values) where the host has them
  (`tests/khronos.sh`: mesa-dev has EGL; `KHRONOS_INC=` adds a directory with `GLES3/gl3.h`)
- a fresh `mkkey` key signs hello.apk and checkapk verifies it (mkkey also self-checks the key
  with a sign/verify round trip before writing anything)

On a device (Waydroid, or an unlocked phone), with `ANDROID_SERIAL` set:

    make -C tests device                # every app; ONLY="pad fetch" for some
    make -C tests device ONLY="fonts rotation"   # fonts, then rotation turning only fonts
    make -C tests device ONLY=widget    # notes' widget: ticked, if it is on the home screen
    make -C tests device ONLY=sheet     # the share sheet: from notes to scan, view and back

`tests/device_test.c` installs each app and uses it through adb: taps, swipes and typing; a
restart after its process is killed in the background (the state must come back); for fetch, a
page from a server in the test, reached through `adb reverse`, and https: a self-signed
certificate from `openssl s_server` must be refused, and, if the device reaches the internet,
a redirect to https://example.com/ is fetched and wrong.host.badssl.com refused. For share the test
is the browser, so the device and this computer must be on the same network. It checks screenshots (did this
part of the screen change, or stay the same) and the app's log, and keeps the screenshots, a
quarter size, in `tests/build/shots/`. When something the rest of an app's test needs fails (a
button is missing, say), it stops there, removes what it put on the device, and goes on to the
next app. To find buttons it sets `debug.capk.test=1`, in which
the runtime answers F12 by logging the screen size, the insets and each button the last frame
drew.

Four tests check a feature, not one app. `film` is `camera`'s videos: stopped, left, closed and cut short by the
end of the app, each must be saved whole, and the first be shown by the phone's own decoder and player. `sheet` shares from app to app through Android's own share
sheet: text to `notes`, the note to `scan`, its QR code to `view` as a picture, that picture to `scan`,
which reads it, and what it says to `notes` again. `rotation` turns each app to landscape and back
(`wm user-rotation`). Each app must redraw at the new size in the same process, with every
button inside the safe area and none on another, and its theme button must work while turned.
`sound`, on Waydroid only, holds a key in `apps/keys` and records it from a null sink loaded into
Waydroid's PulseAudio daemon, so nothing plays aloud; the pitch must be a C within 5 cents. On
Waydroid the tuner's test also plays it tones through a sine source in the same daemon. On a
phone the camera's test takes a photo, checks it is a JPEG the media store knows, and deletes
it; on Waydroid, whose camera fails, it checks that the app says so.

## New app
1. Create `apps/NAME/{Makefile,AndroidManifest.xml,main.c}`: copy `apps/hello`.
2. Implement `app_init`, `app_draw` and `app_input` (see `runtime/capk.h`).
3. Drawing is on demand: call `capk_redraw` when something changes. For animation, call
   `capk_animate(a, 1)`: `app_draw` then runs every vsync (AChoreographer), with `a->dt` the
   seconds since the last frame. `apps/bounce` is an example.

What the runtime offers, and an app that shows each:

- **UI helpers** (`runtime/ui.c`): `capk_dp` (dp to pixels), a `capk_box` type with `capk_inside`
  for hit-testing, `capk_safe` (the screen inside the system bars and the camera cutout),
  `capk_bottom` (where that ends, or the on-screen keyboard starts) and `capk_inset` (a box with
  a margin taken off), `capk_cell` (the i-th of n cells across a row), `capk_fit` (a picture's
  box, its shape kept), `capk_button` and `capk_button_fit`, `capk_text_center` and
  `capk_text_right`, `capk_text_fit` (the largest scale at which text fits a width), and
  `capk_text_wrap` (word-wrapped text in a box, which reports where a cursor goes). They keep no
  state: work out the boxes from the screen size when drawing, and again when a touch comes in.
  `capk_text` takes UTF-8 and draws a hollow box for what the 5x7 font lacks; `capk_utf8_next`,
  `capk_utf8_put` and `capk_utf8_start` read, write and find the start of a character. `apps/pad`
  and `apps/keys` show the pattern. `capk_find` finds one text in another whatever its case and
  accents, for a search as in `apps/notes`, `apps/music` and `apps/read`.
- **Lists that scroll** (`runtime/scroll.c`): `capk_scroll_input` takes the touches and the mouse's
  wheel, and says when one was a tap; `capk_scroll_move` lets a quick swipe run on; `capk_scroll_bar`
  shows how far down it is. `apps/music` and `apps/video` use them.
- **Screen readers** (`runtime/access.c`): TalkBack, switches, voice commands and test tools find on the
  screen what `app_draw` draws, with no work by the app: buttons with their labels, texts, the text
  being edited, lists that scroll.
  - Android knows only views, and the apps have none to show it. So once a screen reader asks, the
    runtime notes each frame's buttons and texts, and leaves out what is drawn over. Two classes
    in every APK, written by `tools/mkdex.c`, hand them to Android (`capk.Access`, `capk.Nodes`), so
    the manifest says `android:hasCode="true"`. Until something asks, this costs under 2 ms, after the
    first frame.
  - A double tap comes to `app_input` as a tap, a swipe with two fingers as a drag. A frame shows where
    the reader is, in the color set for it in the phone.
  - What the runtime cannot know the app says: `capk_access` names a thing drawn some other way, or puts
    texts together (a value and its name); `capk_access_is` says that a button is on, off or the one
    chosen, what to read out for a sign such as `^`, or that it follows the one before it, as columns do; `capk_access_slider` is a bar to set. See
    `apps/noise` and `apps/keys`.
  - `adb shell uiautomator dump` shows what is found.
- **The phone's files** (`runtime/walk.c`): `capk_walk` finds all those of a kind in shared storage,
  as music, video and read do.
- **TrueType text** (`runtime/font.c`), for text to read rather than labels: the 5x7 font
  stays the one for buttons. `capk_font_system("sans-serif")` (or `"serif"`, `"monospace"`)
  opens the phone's font, as libandroid's font matcher picks it, and `capk_font_file` /
  `capk_font_open` a font file or one in memory (from the APK's assets, say).
  `capk_font_text(c, f, x, y, px, color, s)` draws UTF-8 at an em size in pixels,
  anti-aliased; `capk_font_width`, `capk_font_line` and `capk_font_ascent` measure, and
  `capk_font_wrap` wraps in a box as `capk_text_wrap` does, and `capk_font_cut` ends text too
  wide with "...". Without a font (NULL) they draw in the 5x7 one.
  - capk reads the font itself (`cmap`, `hmtx`, `loca`, `glyf`) and fills each outline by the
    area it covers in each pixel, keeping the glyphs it drew. On a Pixel 8, the fonts app's
    first four lines of samples draw in about a millisecond, glyphs filled for the first time
    included.
  - `capk_font_system_style(family, bold, italic)` opens the family's bold or italic file, or
    thickens and slants the outlines where the phone has only one variable font.
    `capk_font_step` is a character's width in 1/64 pixel, for laying out lines yourself, on any
    thread.
  - Not done: hinting, kerning, the other weights of a variable font (its default instance
    draws) and shaping (Arabic, the Indic scripts), whose characters stay boxes.
  - **What the font lacks** is drawn in another of the phone's fonts, whichever the font matcher
    names for the phone's language: Chinese, Japanese and Korean, Thai, arrows and signs. Nothing for
    the app to do, and the 5x7 font (NULL) gets them too. Those for the first three have PostScript
    outlines (CFF, or CFF2 in a variable font), which `runtime/cff.c` reads. A page of 600 different
    Chinese characters takes 35 ms to draw the first time on a Pixel 8, and about 6 ms after that.
  - Where there are no spaces, a line ends between any two characters, but not before a full stop or
    after an opening bracket (`capk_char_breaks`). A long press takes a run of one script there, which
    is about a word.
  - **Emoji** (`runtime/emoji.c`) draw in color in any of these texts, with nothing for the app to
    do. They come from the phone's own emoji font, whichever the font matcher names: Android can
    have got a newer one than it came with. The font's ligatures make one picture of a sequence,
    such as a skin tone, a family or a flag. The picture is either a tree of shapes filled with
    colors and gradients (COLR version 1), or a PNG (sbix, CBDT); each is made once for each size.
    Drawn from the Pixel's COLR font at 64 pixels, its 3870 emoji look as Chromium draws them.
  - `capk_char_next` and `capk_char_start` go through a text by what a person sees as one character:
    an emoji of seven code points, or a letter and its accents. The cursor, backspace, a long press
    and the end of a line all do.
  - `apps/fonts` shows it.
- **Threads and timers** (`runtime/loop.c`): `capk_thread(work, done, data)` runs `work` on a
  thread of its own, then `done` on the main thread, where drawing and input are, so nothing needs
  a lock. `capk_post` hands over results on the way there, and `capk_timer_start` calls a function
  some milliseconds from now. `apps/view` makes its previews so.
- **GPU drawing** (`runtime/gl.c`), with OpenGL ES 3 (`<GLES3/gl3.h>`, all of ES 3.0), for
  scenes the canvas is too slow for. `capk_gl(a, scene)` in `app_init` makes the runtime set up
  EGL on the window; each frame it calls `scene(a, fresh)` to draw with GL, then lays
  `app_draw`'s canvas over it, so buttons and text are drawn as in any capk app. `fresh` says
  the context is new: make the programs, buffers and textures then. `capk_gl_program` compiles
  and links two shaders, logging why not.
  - `app_draw` runs only when the canvas must change (`capk_redraw`, a resize, the theme), on a
    transparent canvas, and only the rows that changed are uploaded: a whole 1080x2400 layer
    takes some 11 ms to upload on a Pixel 8, and a redraw that changes a label about 5 ms in
    all. `scene` runs every frame, with `capk_animate`.
  - The runtime may change any GL state outside `scene`: set what it needs each time. The
    context lives on while the window comes and goes (home and back), and only an app that
    calls `capk_gl` links libEGL and libGLESv3.
  - `apps/gltests` shows it, and `apps/maze` is a game made with it.
- **Assets and files**: files in the app's `assets/` directory go into the APK, and
  `capk_asset(a, "name", &size)` reads one. `capk_load` and `capk_save` read and write files
  in the app's private data directory (the save is atomic). `apps/paint` uses all three.
  `capk_load` also takes a full path, such as an image in shared storage: `apps/view` lists
  folders there with `opendir` and `readdir`, holding `READ_MEDIA_IMAGES` (Android 13+) or
  `READ_EXTERNAL_STORAGE` (Android 12), which show it the images but not other files.
  For a struct, `capk_save(a, "name", &st, sizeof st)` writes it and
  `capk_load_into(a, "name", &st, sizeof st)` reads it back, if the file is that size: start
  the struct with a magic number that changes with its layout, and check it and the values
  after loading. `apps/timer`, `apps/calc` and `apps/snake` keep their state this way.
- **Images**: `capk_image_decode(data, size, max_w, max_h, &img)` decodes PNG, JPEG, WebP,
  GIF, HEIF and whatever else the device can, through Android's
  `AImageDecoder`. The bytes can come from `capk_asset`, `capk_load` or an http body.
  - The image is a `capk_canvas` with premultiplied alpha in sRGB, turned upright by its EXIF
    orientation. `capk_image_free` frees it.
  - A bigger image than `max_w` x `max_h` is decoded smaller, keeping its shape. That is
    sharper and takes less memory than drawing it small.
  - `capk_image_draw(c, &img, x, y, w, h)` stretches it over that box (bilinear) and blends
    it by its alpha. Only what lands on the canvas costs time: about 6 ns a pixel on a
    Pixel 8.
  - An animated GIF or WebP plays with `capk_anim_open(a, data, size, max_w, max_h)`, which
    takes still images too. In `app_draw`, `capk_anim_frame(m)` gives the frame to draw. It
    decodes the next frame in place when its time comes, and a timer asks for a redraw just
    then, so the app keeps drawing on demand. In the background the animation waits.
    `capk_anim_close` frees it.
  - Decoding runs on the thread that asks: on the main one, a phone photo holds the app up for
    a moment. `capk_load` and `capk_image_decode` work on any thread, and `apps/view` decodes
    its browser's previews that way, handing them to the main thread through a pipe. It shows
    it all, and `apps/fetch` shows an image response. An app that never decodes does not link
    `libjnigraphics`.
- **PDF** (`runtime/pdf.c`): `capk_pdf_open(a, fd, fn, user)` opens one, and `fn` is called on the
  main thread with what comes: the pages' sizes, each view drawn, what a search found.
  `PdfRenderer` draws on a thread of its own, since a page can take seconds.
  - `capk_pdf_want` says which views to draw now, the most important first: a whole page, or a
    part of one at any scale. What was asked before and is no longer wanted is dropped.
  - `capk_pdf_find` searches the text, on Android 15 and later. `capk_pdf_read` gives a page's text there, line by
    line, and where each line is.
- **Books and files from elsewhere**: `capk_all_files(a, ask)` says whether the app may read all of
  shared storage (`MANAGE_EXTERNAL_STORAGE` in the manifest), and opens the Settings page for
  it. `capk_opened_file` gives the file of an "Open with" as a descriptor, if the manifest has an
  intent filter for `VIEW`. `apps/read` shows both, and `capk_pdf_*`.
- **The share sheet**: `capk_share_text(a, text)` and `capk_share_file(a, name)` open it, for the user
  to pick the app that gets the text or the file. The file is one of the app's own, or one it can read
  in shared storage. `capk_image_save` writes a canvas as a PNG to share.
  - Another app cannot read the app's files, so it gets an address, `content://PACKAGE.files/...`, and
    asks a `ContentProvider` for it, maybe when this app is gone. `SHARE := 1` in the app's Makefile
    puts that in the APK, a class written by `tools/mkdex.c` whose methods are in C
    (`runtime/share.c`). It is closed to other apps, but for the one file that Android let them read.
    The manifest declares it: see `capk.h` and `apps/view`. Text needs
    none of this.
  - What other apps share comes as with "Open with": `capk_opened_file` gives the file and
    `capk_opened_text` the text and its title, in `app_init`, if the manifest has an intent filter for
    `SEND`. `apps/view`, `apps/notes` and `apps/scan` have one.
  - `capk_open_file(a, name)` opens the file in the app that the user has for its kind.
- **The camera**: `capk_camera_count` and `capk_camera_facing` list the cameras.
  `capk_camera_start(a, i, max_w, max_h)` opens camera `i`, asking for the `CAMERA` permission
  first if the app does not hold it, as `capk_audio_record` does.
  - `capk_camera_frame(a)`, in `app_draw`, gives the newest frame, and each new frame asks for a
    redraw. Frames are canvases turned upright for the screen as it is now, mirrored for a front
    camera; `capk_image_draw` draws them. They are converted from the camera's YUV on the image
    reader's own thread.
  - The frame and photo sizes are a pair of the same shape, so the picture shows what the photo
    will: the largest photo size with a frame size of its shape no bigger than `max_w` x
    `max_h` (the screen's size is plenty).
  - `capk_camera_photo(a, fn, user)` takes a photo, turned as the screen is, and gives `fn`
    the JPEG file on the main thread. An app can write it into `DCIM` or `Pictures` in shared
    storage with `open` and `write`, with no permission, then call `capk_media_scan` for the
    gallery to show it: a file an app writes itself stays out of the media store until it is
    scanned.
  - The camera is closed while the app is paused, for other apps to use, and opened again on
    resume. `capk_camera_state` says when it is waiting for the permission, or another app has
    it.
  - **Films** (`runtime/film.c`, `mp4.c`): `capk_camera_video(a, 1)` makes it a video camera, and
    `capk_camera_record(a, file, index, over, user)` records until `capk_camera_record_stop`, a pause or a full
    phone. The camera draws straight into the encoder's window, so nothing copies the pictures.
    - The frames go into the MP4 file as they come, and a line on each into the index, in the app's own
      directory. The file's tables are made of that at the end, or by `capk_camera_rescue` after the app was ended.
    - Pictures and sound go by different clocks, which may part by a few ms a minute. Both are timed, and the
      pictures' times are told in the sound's, which is what players go by.
  - `apps/camera` uses it all. An app that never starts a camera does not link
    `libcamera2ndk` or `libmediandk`.
- **Compressed sound** (`runtime/decode.c`): `capk_decode_open(fd, rate, channels)` opens an MP3,
  FLAC, Ogg, M4A or WAV file, and `capk_decode_read` gives it as floats at that rate, the one that
  `capk_audio_start` returned: Android's codec decodes, and capk resamples and mixes the channels.
  `capk_decode_seek` goes to a millisecond, `capk_decode_about` says what the file is. It blocks, so
  it belongs on a thread of the app's, which `capk_thread` starts. `apps/music` uses it.
- **Sound written** (`runtime/encode.c`, `mp4.c`): `capk_encode_open(fd, rate, channels, kbps)` and
  `capk_encode_write` make a stream of AAC frames of floats, by Android's encoder. Such a file (`.aac`) can be
  played however it ends, but not sought in; `capk_encode_m4a(from, to)` puts it into an M4A file. capk
  writes that itself: Android's `AMediaMuxer` takes more than a minute for an hour of sound, this 0.2 s.
  `apps/recorder` uses it.
- **Video** (`runtime/video.c`): `capk_video_open(a, fd, ms, fn, user)` opens a file's pictures, and
  `capk_video_draw(v, box, us)`, in a scene of `capk_gl`'s, draws the one for that time, turned and
  in the shape that the file says. A thread of its own decodes up to 4 ahead.
  - The codec draws into an `AImageReader`, whose pictures the GPU samples where they are, as
    `AHardwareBuffer`s: no `SurfaceTexture`, which is a Java class.
  - It has no sound and no clock: `capk_decode_open` reads the sound from the same file, and the
    app says what time it is. `apps/video` does both.
  - `capk_video_seek` goes to the exact picture, or at once to the nearest one that can be
    decoded by itself. `capk_video_still` makes a small picture, for a list.
  - `capk_fullscreen` hides the system's bars, and `capk_orientation` keeps the screen upright or
    lying down.
- **Playing in the background**: Android freezes an app that left the screen, unless it has a
  foreground service, which is a class, as are the listeners that hear of buttons and of other
  players. `capk_media(a, playing, ms, fn)` starts and runs all of it: `fn` is told what to do
  (`CAPK_PLAY`, `CAPK_PAUSE`, `CAPK_NEXT`, `CAPK_SEEK` ...), whether it was pressed in the
  notification, on the lock screen or on a headset, or comes from a call or another player.
  `capk_media_song` gives the title and cover.
  - `PLAY := 1` in the app's Makefile puts three classes in the APK, written by `tools/mkdex.c`,
    whose methods are in C (`runtime/play.c`): `capk.Play`, the service; `capk.Keys`, for the
    media session and the audio focus; `capk.Noisy`, for headphones being unplugged. The
    manifest declares the service and three permissions: see `capk.h` and `apps/music`.
  - `capk_audio_relaxed(1)` before `capk_audio_start` asks for a stream without low latency: on a
    Pixel 8 it calls `fill` 50 times a second, not 500, and is heard some 150 ms later, as
    `capk_audio_latency` says.
- **QR codes** (`runtime/qr.c`): `capk_qr_make(&qr, text)` makes the smallest one that holds the
  text, and `capk_qr_draw(c, &qr, box)` draws it, black on white with its margin. `apps/share` and
  `apps/scan` use them; reading them is in `apps/scan`.
- **Surviving a restart**: Android stops apps in the background, process and all, and starts
  them again when the user comes back, expecting them to look as they did.
  - Put the state in one struct with no pointers in it, and call
    `capk_keep(a, &state, sizeof state)` in `app_init`. The runtime saves the struct when
    Android asks (`onSaveInstanceState`), and `capk_keep` copies it back after a restart,
    returning 1.
  - `apps/tilt` keeps its marbles this way, and `apps/fetch` its address and scroll position.
  - Test it with Home, then `adb shell am kill PACKAGE`, then the launcher.
  - What must outlive the app being closed, like `apps/timer`'s running clocks, goes in a file
    instead.
- **Timers**: to wake up later without drawing, add a file descriptor to the main thread's
  looper: `ALooper_addFd(ALooper_forThread(), fd, ALOOPER_POLL_CALLBACK, ALOOPER_EVENT_INPUT,
  cb, NULL)`. A `timerfd` (`<sys/timerfd.h>`) on `CLOCK_BOOTTIME` makes a timer that also
  counts while the phone sleeps. `apps/timer` uses one for its countdown and one for its ring.
- **Waking the app**: once the app leaves the screen, Android freezes its process within a
  minute or so, and its looper waits too. A swipe off the recents kills the process.
  - `capk_wake_at(a, when)` sets an exact alarm that thaws the process at `when`, so a timerfd
    due then runs on time.
  - If the process was killed, the alarm starts a new one, and `app_init` runs in it with
    `a->activity` NULL: `apps/timer` loads its file there, sees what has ended, and posts the
    alert.
  - This needs one more class in the APK. Android loads native code by itself only for a
    `NativeActivity`, so the alarm's broadcast goes to `capk.Wake`, a receiver that loads
    `libmain.so` and whose one method is C (`runtime/wake.c`). `tools/mkdex.c` writes it.
  - To use it, put `WAKE := 1` in the app's Makefile, and in the manifest
    `<receiver android:name="capk.Wake" android:exported="false"/>`.
  - A force stop cancels the alarm until the app is next opened. So does a reboot, unless the
    receiver has an intent filter for `BOOT_COMPLETED` (and the app the permission
    `RECEIVE_BOOT_COMPLETED`): then `app_init` runs once the phone is unlocked after a reboot,
    again with `a->activity` NULL, and can set the alarm again, as `apps/timer` does.
  - An alarm cannot open the app's activity: Android 13+ blocks activity starts from the
    background, except a notification's full-screen intent, which the system sends.
- **A home screen widget**: `capk_widget(a, draw, tap)`, in `app_init`. `draw(a, c)` draws it on a
  canvas of the size the user gave it, with the same functions as the app. `apps/notes` has one.
  - In `draw`, `capk_widget_tap(box, what, label)` names a place: a tap there calls `tap(a, what)`, and
    the widget is drawn again, with the app still closed. A tap anywhere else opens the app.
  - `capk_widget_update(a)` says that what it shows has changed. While the app is on the screen, that
    waits until the app leaves it.
  - The launcher shows a widget in its own process and takes only a `RemoteViews`: a layout from the
    APK and what to change in it. capk's layout (`mk/widget_layout.xml`) is one picture with an empty
    view over it for each place to tap, so no app needs a layout of its own.
  - It is drawn once for each size the launcher may show it in (upright and lying down) and twice for
    the theme AUTO, light and dark: the launcher picks, so a change of the system's setting or a turn
    of the screen does not start the app. Android limits a widget's pictures to 1.5 screens in all;
    where they would be more, they are drawn smaller and stretched.
  - Android says that a widget was added, resized or tapped by a broadcast to `capk.Widget`, a class
    like `capk.Wake`, whose method is in `runtime/widget.c`. It starts the process if need be, with
    `a->activity` NULL in `app_init`.
  - To use it, put `WIDGET := 1` in the app's Makefile, and in the manifest the
    receiver that `apps/notes/AndroidManifest.xml` has. A `widget.xml` in the app's directory
    gives other sizes than `mk/widget.xml`.
  - `capk_widget_pin(a)` has the launcher ask the user whether to add one; `capk_widget_count(a)` says
    how many there are.
- **Work every so often**: `capk_job(a, 60, fn)`, in `app_init`, has Android call `fn` about every hour when there
  is a network, also with the app closed and after a reboot; 0 minutes ends it. The app may go on after `fn`, with
  `capk_http_get` say, until it calls `capk_job_done(a)`.
  - Android chooses the time, 15 minutes apart at the least, and less often for an app that is hardly used.
  - It is Android's `JobScheduler`. `JOB := 1` in the app's Makefile puts `capk.Job` in the APK, a service whose
    methods are in `runtime/job.c`, and the manifest has it and two permissions: see `apps/weather`.
  - To try it: `adb shell cmd jobscheduler run -f org.capk.weather 27506`.
- **Light and dark**: `a->dark` says whether to draw dark. It follows the system's dark mode
  setting, and changes while the app runs, unless the app's override says otherwise:
  `capk_set_theme(a, a->theme + 1)` goes AUTO, LIGHT, DARK and keeps the choice in a file.
  `capk_theme_button` draws the button for it, in the box `capk_theme_box` gives at the right of
  a top bar, or any other. The runtime turns the status and navigation bars' icons dark over a
  light theme and light over a dark one. Each app keeps two palettes and picks one at the start
  of `app_draw`; `apps/hello` is the smallest example. Add `uiMode` to the manifest's
  `configChanges`, as the apps do, so a change of the system's setting does not restart the
  activity.
- **The configuration**: `a->config` is an `AConfiguration` (`<android/configuration.h>`) of
  the configuration as it is now: orientation, size in dp, locale, dark mode. The runtime
  updates it when the configuration changes. `activity->assetManager` keeps the configuration
  from the start: an app that handles the change itself, as these manifests ask, gets new
  resources, and the first asset manager is not told. `apps/devinfo` shows it all.
- **Coming and going**: `capk_on_lifecycle(fn)` calls `fn(1)` at each resume and `fn(0)` at
  each pause. The process can also outlive its activity (Back closes it): then `a->activity`
  is NULL, files still work, and so do notifications.
- **Sound**: `capk_audio_start(a, channels, fill, user)` opens a low-latency AAudio stream;
  `fill` writes float samples on AAudio's own thread. The runtime stops the stream on pause
  (unless `capk_media` keeps it going), starts it on resume, and reopens it when the output
  device changes. `apps/keys` shows how to share state with the audio thread. An app that never
  calls it does not link `libaaudio`.
- **Recording**: `capk_audio_record(a, channels, take, user)` opens an AAudio input stream the
  same way; `take` gets the microphone's float samples on AAudio's thread. It needs
  `RECORD_AUDIO` in the manifest. If the app does not hold it, the call asks for it and
  returns 0, and the stream opens when the app resumes with it granted; until then
  `capk_permission(a, "android.permission.RECORD_AUDIO", 0)` says no, which the app can show.
  It asks for the input meant for live performance (`VOICE_PERFORMANCE`, low latency) and
  takes the default input where the device lacks it. Playing and recording can run at once.
  `apps/tuner` is the example. After `capk_audio_relaxed(1)` it is the input for recordings instead.
- **Recording on in the background**: `capk_record_background(a, &notice)` keeps the microphone on with the app
  closed and the screen off, by a foreground service whose notification is `notice`. `RECORD := 1` in the app's
  Makefile puts its class, `capk.Record`, in the APK, written by `tools/mkdex.c`, with its methods in C
  (`runtime/record.c`). The manifest declares it and four permissions: see `capk.h` and `apps/recorder`.
- **Other work in the background**: `capk_background(a, &notice, awake)` does the same for what is neither sound nor
  a place, such as a program in `apps/term`. `STAY := 1` puts its class, `capk.Stay`, in the APK
  (`runtime/stay.c`). Its service is of the type `specialUse`, for which Google Play wants a reason; Android itself
  does not ask.
- **Sensors**: `capk_sensor_start(a, ASENSOR_TYPE_ACCELEROMETER, period_us, fn)` calls `fn`
  with each sensor event on the main thread, only while the app is resumed (the sensor is off
  while paused). It returns -1 if the device has no such sensor. `<android/sensor.h>` follows
  the NDK, except that C99 has no anonymous unions: the NDK's `e->acceleration.x` is
  `e->u.vector.x` in capk. A sensor's axes are the device's, however the screen is turned:
  `capk_rotation` says how it is. `apps/compass` runs several sensors at once.
- **Where the phone is**: `capk_location_start(a, 1000, fn)` calls `fn` with a place each second: the
  latitude and longitude, how exact they are, the altitude, the speed and the way it moves. It is the
  GPS's, not a guess from the Wi-Fi around, so it takes an open sky; `capk_location_status` has the
  satellites for while the user waits. Like a sensor, it is off while the app is paused.
  - `capk_location_background(a, &notice)` keeps it on with the app closed and the screen off, by a
    foreground service whose notification is `notice`. It needs no "allow all the time" from the user, as
    it starts while the app is on the screen.
  - Android has this in Java only, and calls back. `LOCATION := 1` in the app's Makefile puts three
    classes in the APK, written by `tools/mkdex.c`, whose methods are in C (`runtime/location.c`):
    `capk.Place` and `capk.Sky`, which hear of places and satellites, and `capk.Follow`, the service.
    The manifest declares the service and five permissions: see `capk.h` and `apps/track`.
  - `capk_location_once(a, fn)` asks just once, and only for about where the phone is, by the Wi-Fi and the cells
    around. `LOCATION := once` leaves the service out, and the manifest needs `ACCESS_COARSE_LOCATION` alone: see
    `apps/weather`.
  - To try it at a desk: `adb shell appops set com.android.shell android:mock_location allow`, then
    `adb shell cmd location providers add-test-provider gps`, `... set-test-provider-enabled gps true` and
    `... set-test-provider-location gps --location 51.4779,-0.0015 --accuracy 4`; at the end
    `... remove-test-provider gps`. `tests/device_test.c` does so.
- **Bluetooth LE**: `capk_ble_scan(a, fn)` calls `fn` with each advertisement that is heard, while the app is on
  the screen. `capk_ble_connect(a, address, fn)` connects one device, `capk_ble_value_at` has what values it offers,
  and `capk_ble_read` and `capk_ble_listen` ask for them; `fn` gets the bytes.
  - Java only, and calls back, as the location does: `BLE := 1` in the app's Makefile puts `capk.Near` (the scan),
    `capk.Link` (the connection) and `capk.Radio` (Bluetooth switched on or off) in the APK, whose methods are in
    `runtime/ble.c`. The manifest has two permissions, which are one question to the user: see `apps/blue`.
  - Android does one thing at a time with a connection, and fails the next one asked for. The runtime has a queue.
  - Android ignores an app that starts a scan more than five times in 30 s, without a word. The runtime waits then.
- **The launcher icon**: an `icon.c` next to `main.c` that defines `app_icon(c)`.
  - It draws on a canvas, like `app_draw`, but on the build machine. `tools/mkicon.c` renders
    it at 4x and scales it down, which smooths the edges, then writes
    `res/mipmap-xxxhdpi/icon_fg.png`. The manifest names it with
    `android:icon="@mipmap/icon"`.
  - It is an adaptive icon, so the launcher crops it to its own shape: keep what matters inside
    the middle circle (see `runtime/capk.h`).
  - An image works too: `icon.png`, square, with `ICON_BG := RRGGBB` in the Makefile for the
    color behind it.
  - `app_icon_mono(c)`, also in `icon.c`, draws the themed icon of Android 13+, which the
    launcher colors to suit the wallpaper. It starts black: draw the shape in white, and leave
    holes in black where the color icon has details. mkicon turns brightness into the alpha
    of `icon_mono.png`, the adaptive icon's `<monochrome>` layer. Without it, a themed home
    screen shows the color icon as it is. With an `icon.png`, an `icon_mono.png` (white, with
    alpha) does the same. Every example app has one; sharing a `draw` function with the color
    icon, as `apps/timer` does, keeps the two in step.
- **Text the user edits** (`runtime/edit.c`): a `capk_edit` is a string with a cursor and a
  selection, in a box of the screen. `capk_edit_input`, `capk_edit_draw` and `capk_edit_over`
  do the rest: a tap places the cursor, a long press selects a word, handles set both ends of
  the selection, a menu cuts, copies, pastes and selects all, and both keyboards type into it.
  It is wrapped lines, or a single one that scrolls sideways. `apps/fonts` is a short example;
  `apps/notes` lays out its own text and leaves the editing to it.
- **Java APIs through JNI** (`runtime/jni.c`, `<jni.h>`), with no Java code in the APK:
  - `capk_toast`, `capk_vibrate` (needs the `VIBRATE` permission), `capk_clipboard_set` /
    `capk_clipboard_get`, `capk_open_url`, `capk_media_scan` (a new file in shared storage, into
    the media store), and `capk_key_char` (the character a key event types).
  - `capk_keyboard` opens the on-screen keyboard, which types into a `capk_edit`'s text (see
    below), in UTF-8: it sees what is there, so its suggestions and corrections work as in any
    other app. `a->keyboard_up` and `a->keyboard_height` follow it, also when the user closes it.
  - The runtime asks the window for its real insets, so `a->safe_top`, `safe_bottom`,
    `safe_left` and `safe_right` fit the status bar, navigation bar and camera cutout;
    `capk_safe(a)` is the box inside them.
  - `apps/pad` uses them all.
- **Notifications**: `capk_notify(a, id, &notice)` posts one.
  - It has a title and text, and a clock the system draws, counting up from a time or down to
    one.
  - It is either quiet and ongoing (asking for a status bar chip on Android 16+), or an alert,
    which rings with the alarm sound until seen and opens the app over the lock screen
    (`capk_lock_screen` lets it show there).
  - Its status bar icon is a canvas the app draws.
  - `capk_permission` checks a runtime permission, and asks for it: notifications need
    `POST_NOTIFICATIONS` from Android 13.
  - `apps/timer` uses them; see its manifest for the permissions.
- **The network**: add `<uses-permission android:name="android.permission.INTERNET"/>` to the
  manifest. `capk_http_get(a, "https://...", fn, user)` does the request on a worker thread and
  calls `fn` on the main thread with the status, headers and body; `capk_http_header` finds
  one header. https goes through Android's own TLS, Java's `SSLSocket` called by JNI: TLS 1.2
  and 1.3, the certificate checked against the CAs the system trusts and the host's name, and
  fixes that come with the OS. capk's C code still writes the request and reads the response
  (HTTP/1.0); `r->tls` says what was spoken, such as "TLSv1.3 TLS_AES_128_GCM_SHA256".
  - `capk_http_send(a, "https://...", &request, fn, user)` sends something: a body, such as JSON, or a
    form's fields, with files among them (`multipart/form-data`), by POST or another method, with headers of
    the app's own, such as `Authorization`. What a user typed cannot add a header.
  - Not done: HTTP/1.1, which a few servers insist on; one connection for several requests; cookies, which the
    app can take from `Set-Cookie` and send itself; a file sent in pieces: all of it is in memory.
  The BSD socket API (`<sys/socket.h>`,
  `<netdb.h>`, `<poll.h>`, `<pthread.h>`) is there too, for anything else.

Ideas for what to add next are in `TODO.md`.

See `bench/RESULTS.md` for build times, memory and sizes; `bench/run.sh` measures them again.

## License
Public domain, under the [Unlicense](LICENSE).
