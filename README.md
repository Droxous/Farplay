# Farplay

A free Remote Play client for PlayStation 5 and PlayStation 4: play your console from a Windows, Linux or macOS computer, an Android phone or tablet, or an iPhone or iPad, at home or over the internet.

Farplay is one code base for all of these. The streaming protocol comes from the open-source [chiaki-ng](https://github.com/streetpea/chiaki-ng) library; the app around it (interface, input, video, audio) is written in C++ with SDL3, Dear ImGui and FFmpeg.

> **Status: early.** Farplay has been used for streaming from a PS5 to a Windows PC, also over the internet. On the other systems it builds and passes its automated tests, but streaming with it still has to be proven on real devices. Expect rough edges and please report them.

This project is not affiliated with or endorsed by Sony Interactive Entertainment.

## What it does

- Finds consoles on your network by itself, also on networks that block broadcasts; consoles elsewhere can be added by address
- Pairs with the 8-digit code from the console, wakes the console from rest mode and connects with one click or tap
- Play a PS5 over the internet through your PlayStation Network account, without forwarding ports
- 1080p, 720p, 540p or 360p at 60 or 30 fps, H.265 or H.264, HDR on PS5, adjustable bitrate, separate presets for home and away (away starts at 720p and 8 Mbit/s, which fits through most home connections)
- Automatic bitrate that follows your connection: after each stream it goes down if there was trouble, or up after a long steady one, separately for home and away and for each resolution
- Hardware video decoding on every platform (D3D11, VideoToolbox, MediaCodec, VA-API), with software decoding as a fallback
- DualSense and DualShock 4 support: touchpad, motion sensors, rumble, and on PS5 adaptive triggers and haptic feedback; any other controller SDL knows works too
- Every controller button can be given another job, back paddles included; sticks can be swapped; a DualSense's mute button switches the microphone
- Keyboard and mouse as a controller, with keys you can rebind; the mouse can be the touchpad or move the camera like in a PC game
- On-screen controls for touch screens that you can arrange yourself: move, resize or hide every button; the phone's own motion sensors can stand in for the controller's
- Microphone for voice chat, with background noise reduction
- Login passcode entry (and optionally remembering it), statistics in two sizes (the four figures that matter, or everything), fullscreen, fit/zoom/stretch
- Reconnects by itself when the connection drops, and keeps trying for a while (a recording goes on in a new file); shows a small sign when the network can't keep up
- Made for mouse, touch, keyboard and controller alike, with a layout of its own for computers, tablets and phones, and an interface size you can set
- Screenshots of the game as PNG files, and a warning when the controller's battery runs low
- Can connect to your console as soon as the app starts
- Recording and instant replay on computers: record the stream, or save the last 15, 30 or 60 seconds after something worth keeping has happened. The video is stored exactly as the console sent it, so it costs no quality
- Profiles: a set of controls per game (buttons, keys, mouse, touch layout, motion aiming, button help), switched by itself at home when the console starts that game
- Aiming with motion: turn a DualSense, DualShock 4 or Switch Pro controller (or the phone) to move the camera in any game
- Button help: buttons that stay held after one press, and rapid fire; one-handed layouts for the on-screen controls
- Connection test that measures how quickly and evenly the console answers and suggests a resolution; optionally the resolution adjusts itself from one stream to the next
- Weak link finder: when the stream has trouble, says whether it is this device's connection, the console's, or something beyond your router
- Controller only: use this device as a controller and keyboard for the console while the game stays on the TV
- Stays smooth by itself: sound keeps in step with the picture after a hiccup in the network (it catches up instead of cutting out), the picture doesn't fall a screen refresh behind, and on Windows the Wi-Fi adapter doesn't search for other networks while you play
- A report after every stream that says where the time went and what stood out: the network (lost or late pictures), this device (decoding, waiting) or the display. Settings > Help and reports > Last stream; it stays on the device and names neither you nor your console
- A list of past streams that shows how smooth each one was, at home and away, and whether the last one was better than those before: for finding out what a network cable or another place for the router brings
- A graph of the last minute while you play (with the statistics), which shows every hold-up on the way from the console
- Glow around the picture: soft light from the picture's edges where it doesn't fill the screen, instead of black bars
- Night mode for the sound: voices and quiet sounds get louder, explosions softer
- Sharpening for a crisper picture at lower resolutions, and on Windows a better way of enlarging it to a big screen, both done by the graphics card
- Help when the connection stays bad: offers to go on with a lower resolution during the stream, or does it by itself if you allow that
- Buttons are sent the moment they are pressed, without waiting for a picture being drawn (Windows, Linux)
- Mini window: the game in a small window that stays on top of the others, with the controller still playing while you use another app
- If Farplay ever crashes, it notes down where, for you to pass on (Settings > Help and reports > Last crash)
- Shows each step while it connects, and if one fails, says which and what to do about it
- Says on the start screen when there is a newer version
- Desktop shortcuts (Windows, Linux) that connect to a console or wake it with one click
- Experimental: type into the console's text fields with this device's keyboard
- Evens out the movement when the network delivers pictures in bunches, by keeping one or two back only while that is needed, with separate settings for home and away (Settings > Video > Smoothness)
- "Direct video" keeps decoded pictures on the graphics chip instead of copying them into memory and back. On by default on Windows; experimental, and off by default, on iPhone, iPad, Mac, Android and Linux (Settings > Video > Screen and graphics)

## Getting the app

Builds for every platform are produced by GitHub Actions on each change. Open the repository's **Actions** tab, pick the latest successful **Build** run and download the artifact for your device:

| Artifact | For |
| --- | --- |
| `Farplay-windows-setup` | Windows 10/11, 64 bit: the installer |
| `Farplay-windows-x64` | The same without installing: a folder to run it from |
| `Farplay-android-arm64` | Android 9 or newer (phones, tablets, Android TV) |
| `Farplay-ios` | iPhone and iPad, iOS/iPadOS 15 or newer (unsigned, see below) |
| `Farplay-macos-arm64` | macOS 12 or newer on Apple silicon (only built on request, see below) |
| `Farplay-linux-x64` | Linux, 64 bit: a plain build for Ubuntu 24.04 and an AppImage for other recent distributions and the Steam Deck |

GitHub hands out every artifact as a zip file (you have to be signed in to GitHub to download it): unpack it first to get at the app inside.

GitHub deletes these artifacts after a while (90 days unless you changed it). To keep a version for good, push a tag that starts with `v` (for example `git tag v0.1.0 && git push origin v0.1.0`): everything is built once more, the Mac app included, and the packages are attached to a release on the repository's **Releases** page.

### Windows

Unpack `Farplay-windows-setup` and run the installer. It installs for your user only and needs no administrator; a newer installer started over it is an update. Or unpack `Farplay-windows-x64` anywhere and run `Farplay.exe`. Both use the same settings, which also stay when Farplay is removed (they are in `%APPDATA%\Farplay`). Windows may warn that the app is from an unknown publisher the first time (More info > Run anyway), and will ask whether to let it through the firewall: allow it on private networks, otherwise consoles can't be found.

### Android

Copy `Farplay-android-arm64.apk` to the device and open it; Android asks once for permission to install apps from that source. Updates install over the previous version and keep your settings.

### iPhone and iPad (from a Windows PC, no Mac needed)

Apple only lets apps run that are signed for your device, so the `.ipa` has to be signed with your own Apple ID while it is installed. Two free tools do this from Windows:

- **[Sideloadly](https://sideloadly.io/)**: install iTunes and iCloud for Windows from Apple's website (not the Microsoft Store versions), connect the device by USB, drag `Farplay-ios.ipa` into Sideloadly, enter your Apple ID and press Start.
- **[AltStore](https://altstore.io/)**: installs a small store app on the device, which can then install the `.ipa` and re-sign it over Wi-Fi.

Afterwards, on the device:

1. Settings > General > VPN & Device Management: trust your Apple ID as a developer.
2. Settings > Privacy & Security > Developer Mode: switch it on (iOS 16 and newer; the device restarts).
3. Start Farplay and allow **Local Network** access when asked. Without it the app can't see your console (Settings > Privacy & Security > Local Network if you need to change it later).

With a free Apple ID the signature lasts 7 days; install again (or let AltStore refresh it) to renew. Your settings and paired consoles are kept as long as you don't delete the app.

### macOS

The Mac app is not built on every change. To get one, open Actions > Build > Run workflow, and download the artifact when the run has finished.

Unzip and move `Farplay.app` to Applications. The app isn't notarised: the first time, right-click it and choose Open, or allow it under System Settings > Privacy & Security.

### Linux

The artifact holds two things:

- `Farplay-linux-x86_64.AppImage`: one file that brings its libraries along. Make it executable (`chmod +x`) and run it. This is the one for the **Steam Deck** and for distributions other than Ubuntu 24.04. It needs a system about as new as that (glibc 2.38 or later): Debian 12 and Ubuntu 22.04 are too old for it.
- `Farplay-linux-x64.tar.gz`: the plain build. Unpack and run `./Farplay`. It needs FFmpeg 6 (libavcodec 60), Opus, OpenSSL 3, json-c, miniupnpc and libevent from your distribution, as on Ubuntu 24.04.

**Steam Deck.** In desktop mode, copy the AppImage to the Deck, make it executable (right-click > Properties > Permissions), start it once and pair with your console. Then, in Steam, Games > "Add a Non-Steam Game to My Library" and pick the AppImage, so it can be started from gaming mode with the Deck's controls. To go straight into the stream, set the shortcut's launch options to `--connect "Name of your console"`. The AppImage is built and started by the automated build but has not been tried on a Deck yet; if it doesn't start there, please report what it prints when run from a terminal.

## First steps

1. **Prepare the console.** On a PS5: Settings > System > Remote Play > Enable Remote Play. To be able to wake it: Settings > System > Power Saving > Features Available in Rest Mode > Stay Connected to the Internet and Enable Turning on PS5 from Network. (PS4: Settings > Remote Play Connection Settings, and Power Save Settings > Set Features Available in Rest Mode.)
2. **Sign in to PlayStation Network** in Farplay. The app opens Sony's sign-in page in your browser; after signing in you land on an almost empty page. Copy that page's address and return to Farplay, which picks it up from the clipboard. Your password is only ever typed into Sony's website.
3. **Pair.** Select your console in Farplay, then on the PS5 open Settings > System > Remote Play > Link Device and type the 8 digits shown there into Farplay.
4. **Play.** Select the console. If it is in rest mode, Farplay wakes it first.

Away from home, sign-in is all it takes: every PS5 of your account that has Remote Play enabled appears in the list and connects over the internet. A PS4 can be played on its own network only. Use a wired connection for the console if you can; it matters more than anything else for stream quality.

## Controls

On a touch screen the on-screen controller appears by itself when no gamepad is connected. Touching the picture acts on the console's touchpad. Three fingers on the picture, or the Menu button at the top, open the stream menu.

With a controller, L1 + R1 + L3 + R3 together open the stream menu.

**Arranging the on-screen controls.** Settings > On-screen controls > "Arrange the buttons" shows the on-screen controller on its own. Drag a button to where your thumb is, then make it larger or smaller or hide it. The four face buttons move together. "Reset everything" brings the usual layout back. Opened from the stream menu's Settings, the game's picture stays in the background.

**Changing what controller buttons do.** Settings > Controller > "Controller buttons" lists every button and trigger of your controller with the PlayStation button it stands for. Change any of them, for example to put L3 and R3 on back paddles, or set one to "Nothing". The line above the list shows what the console would see while you press buttons, so you can check the result without starting a game. The extra button (mute on a DualSense, share or capture on others) turns the microphone on and off unless you give it another job.

Keyboard, by default (rebind in Settings > Controller):

| Key | Button | Key | Button |
| --- | --- | --- | --- |
| Enter | Cross | Backspace | Circle |
| \\ | Square | C | Triangle |
| Arrow keys | D-pad | W A S D | Left stick |
| I J K L | Right stick | 2 / 3 | L1 / R1 |
| 1 / 4 | L2 / R2 | 5 / 6 | L3 / R3 |
| O | Options | F | Create |
| T | Touchpad click | Esc | PS button |

The mouse moves a finger on the touchpad while its left button is held; the other buttons click the touchpad. In Settings > Controller it can be switched to move the camera instead: the mouse then drives the right stick, the left button is R2, the right button L2 and the middle button R3, and its speed can be adjusted. The stream keeps the pointer in that mode; F1 opens the menu and frees it. A stick can only turn the camera as fast as the game allows, so raise the camera sensitivity in the game's own settings for the best feel.

| Shortcut | Action |
| --- | --- |
| F1 or Ctrl+M | Stream menu |
| F11 or Alt+Enter | Fullscreen |
| F7 | Mini window and back (computers) |
| F8 | Take the lower resolution Farplay offers when the connection stays bad |
| Ctrl+S | Statistics |
| F12 or Ctrl+P | Screenshot (saved to Pictures/Farplay) |
| F10 | Start or stop a recording (saved to Videos/Farplay) |
| F9 | Save the last seconds (with instant replay turned on) |
| Ctrl+Up / Ctrl+Down | Volume |
| Ctrl+Q | Disconnect |

Closing the window during a stream does what Settings says about disconnecting. If that is to ask, the stream menu opens; closing the window again then ends Farplay.

To connect as soon as Farplay starts, open a paired console's menu (the three dots on its card) and turn on "Connect when Farplay starts".

**Recording and instant replay** (Windows, Linux, macOS). F10, or "Record" in the stream menu, records until you stop it. For instant replay, choose a length in Settings > Video > Recording; F9 or "Save the last ... seconds" then writes what just happened to a file. A controller button can be given either job in Settings > Controller. The files are Matroska videos (.mkv) holding the console's own video and sound, not re-encoded; VLC and mpv play them everywhere, Windows' own player needs its HEVC extension for H.265 streams. Two things to know: a recording starts at the next complete picture, which Farplay asks the console for, so the first moment after pressing the key may be missing; and while recording or with instant replay on, Farplay asks for such a picture every ten seconds (players can only jump to those), which can cost a little quality on a slow connection.

**Profiles.** Settings > Profiles holds extra sets of controls. Make one while the console is running a game and it is tied to that game: at home, where the console says what it is running, Farplay switches to it when the game starts and back to the standard controls afterwards. Over the internet, or for profiles not tied to a game, pick the profile in the stream menu. Picture and sound settings are shared by all profiles.

**Aiming with motion and button help.** Settings > Controller > "Aiming with motion" adds the controller's turning to the right stick, always or only while L2 is held, so it works in games that have no motion aiming of their own. "Button help" lets chosen buttons stay held after one press (press again to let go) or fire rapidly while held. For playing with one hand on a touch screen, the layout editor has "For the left hand" and "For the right hand".

**Connection test.** In a console's menu, "Test the connection" asks the console 25 times and shows how many answers came back, how long they took and how evenly. It says how reliable the path is, not how much data it carries, and it works for consoles reachable on your network (not over the internet). With Settings > Video > "Adjust the resolution by itself", a stream that kept stuttering makes the next one start one resolution lower, and a long steady one moves it back up.

**Controller only.** "Controller only" in a console's menu connects without picture or sound: the game stays on the TV and this device is its controller and keyboard, handy for typing or when the real controller is charging. The console still sends a small stream, which Farplay throws away, so a little bandwidth is used.

**Shortcuts and the command line.** "Make desktop shortcuts" in a console's menu (Windows, Linux) makes two shortcuts: one that connects to that console and one that wakes it from rest mode. They use `Farplay --connect "Name"` and `Farplay --wake "Name"`, which also work from scripts. Waking needs the console on your own network.

**Mini window** (computers). F7, or "Mini window" in the stream menu, puts the game into a small window that stays on top of the others. Drag and resize it like any window; Farplay remembers its place. While it is there, your controller keeps playing even when another app is in front. F7 goes back, and so does opening the stream menu.

**When the connection stays bad.** If about a third of the last half minute had trouble, Farplay offers the next lower resolution: press F8, click or touch the offer, or find it in the stream menu with the controller. The picture pauses while the stream starts again. Settings > Video > "When it stays bad" can make this happen by itself (at home only; over the internet Farplay always asks, because connecting takes longer there) or turn it off. The lower resolution lasts until you are back at the list of consoles.

**When the connection breaks off.** If nothing at all comes from the console any more, Farplay notices after about 8 seconds at home and 15 over the internet, ends that stream and connects again, several times if it has to; "Cancel" stops that. If this device has moved to another network meanwhile, it goes on over the internet. After a sleep of more than five minutes it asks first. If it doesn't get through, the page says at which step it failed and offers what helps: another try, pairing again, or trying harder over the internet. Settings > Connection turns the reconnecting off.

**Weak link finder.** During a stream Farplay asks your router four times a second for a sign of life, and at home the console twice a second. When the stream has trouble it compares who stopped answering: if the router did too, the trouble is between this device and the router; if only the console did, it is between the router and the console. After a few such moments the "Unstable connection" sign names the place, and the stream report says what helps. "Test the connection" in a console's menu does the same comparison without a stream. Some routers, and some kinds of Linux, don't allow being asked this way; then nothing is said.

**Automatic bitrate.** With the bitrate on "Automatic", Farplay starts with what is usual for the resolution and learns from each stream of more than a minute. If more than one second in twenty had trouble, the next stream uses a quarter less. After five steady minutes that really used most of the limit, the next one may use a fifth more, up to twice the usual at home and a third more over the internet. Pictures that often come late in bunches (more than 60 ms apart in one second in ten) keep it from going up, and in three seconds in ten take back what was added; below the usual it only goes when something is really lost. When two steps down haven't helped, as with Wi-Fi that drops out now and then at any bitrate, it goes back to where it began. It learns this for each resolution by itself, as what works at 360p says little about 1080p. "Forget what was learned", in the same list, starts that over. A bitrate you set yourself is never changed.

**Direct video.** The graphics chip decodes the pictures, and with this they stay on it until they are shown. At the start of each stream Farplay compares a picture shown this way with one that took the usual way, and goes back to the usual way if they differ (not on Android, where the system doesn't allow the comparison). HDR takes the usual way on Linux and Android. On Linux it needs VA-API and a restart of Farplay after switching it on. Tried on a real device so far: Windows only.

**Crash reports.** Should Farplay stop by itself, it writes down where in the app that happened and the last lines of its log, and shows that at the next start with a button to copy it. Addresses, names of folders and long codes are taken out. Nothing is sent anywhere.

**New versions.** Once a day Farplay asks GitHub for the latest published version and says so on the start screen if there is a newer one. Nothing is installed by itself, and nothing about you is sent. Settings > Help and reports > "Look for new versions" turns it off. This needs a version published on the Releases page of a public repository; until there is one, nothing is shown.

**Smoothness.** Many networks, Wi-Fi above all, hold everything up for a few hundredths of a second now and then and deliver two or three pictures at once afterwards. "Quickest" always shows the newest, which has the least delay but makes the picture hop each time. "Automatic" keeps one or two pictures back and bridges the hold-ups with them, and gives that up again while the network is calm; each picture kept back is 17 ms of delay on a 60 Hz display. "Smoothest" keeps up to three. There is one setting for home and one for away. On displays faster than the stream the pictures are spaced evenly as well. It needs VSync; on Android it does not work together with "Direct video". Tried on a real device so far: Windows at 60 Hz only.

**Past streams.** Settings > Help and reports > "Past streams" lists every stream of more than a minute (the last 200) with its length, picture, losses and delays. "Smooth" is the share of seconds in which no picture was held up for longer than about 60 ms on its way; Farplay hides much of that by keeping pictures back, so a stream can feel better than its number. When there is enough to go by, a sentence says how the last stream compares with up to five before it from the same place. Choosing a stream opens its report, as long as that is among the last 20. The list is made with the stream reports, stays on the device, and can be cleared.

**The last minute at a glance.** With the statistics on (Ctrl+S or the stream menu), a graph shows the longest wait for a new picture in each quarter of a second. Grey is normal, yellow uneven; red, above the line, is a hold-up you may notice.

**Glow and night mode.** Settings > Video > "Glow around the picture" sets how bright the light next to the picture is, down to off. It is made on the graphics card from a tiny copy of the picture and isn't available with HDR output. Settings > Sound > "Night mode" brings loud and quiet closer together without adding any delay; recordings keep the original sound.

**Sharpening, enlarging and HDR.** Settings > Video > Sharpening makes a soft picture crisper, most visibly below 1080p. On Windows, "Better enlarging" next to it draws edges cleaner when the picture is smaller than the window, such as 720p on a big screen. There the graphics card does both, so they work together with "Direct video". "HDR output" (Windows, macOS, iOS; experimental) asks the system for an HDR picture instead of converting HDR games to standard brightness; it needs an HDR display with HDR turned on in the system, takes effect when Farplay is restarted, and has not been tried on real hardware yet.

**Typing (experimental).** With Settings > Connection > "Type for the console on this device" turned on, a text field opens in Farplay whenever the console asks for text, so you can use your keyboard, or your phone's, instead of picking letters with the controller. This part of the Remote Play protocol is not used by other open clients on PS5 and has not been tested on a console yet: if text entry misbehaves with it, turn it off again.

## If something doesn't work

- **The console isn't found.** Press "Search again", which asks every address on your network directly. Check that the device is on the same network as the console (not a guest network), that Remote Play is enabled on the console, and on iPhone/iPad that Local Network access is allowed. You can always add the console by its IP address.
- **Pairing fails.** The account signed in to Farplay has to be the one signed in on the console, and the 8-digit code is only valid while the console shows it: each time the page is opened there is a new one.
- **It won't connect away from home.** Phone hotspots and some mobile networks change the ports of outgoing connections. Turn on Settings > Connection > "Try harder over the internet" and try again; connecting takes a little longer with it. If Farplay says that this network doesn't let the connection through, as in some hotels and offices, only another network helps, for example a phone's hotspot.
- **The sound comes out of the controller.** A DualSense or DualShock 4 on a cable is also a sound device, and Windows may choose it. Settings > Sound > Output device picks another one.
- **The picture stutters.** Lower the resolution or bitrate in Settings > Video, use 5 GHz Wi-Fi or a cable, and check the statistics overlay: packet loss and lost frames point at the network ("Unstable connection" appears on screen when it happens), dropped frames at the device. A dropped frame every now and then is normal: when pictures start queuing up for the display, one is left out to keep the delay short. After the stream, Settings > Help and reports > Last stream shows a report that names the cause in a sentence and lists every second of the stream; "Copy to clipboard" there is the thing to attach when asking for help.
- **Anything else.** Settings > Help and reports > Log has the details; include it when reporting a problem (it never contains your password, but remove your console's name if you prefer).

## Building from source

Get the source with its submodules:

```sh
git clone https://github.com/Droxous/Farplay.git
cd Farplay
git submodule update --init third_party/chiaki-ng
git -C third_party/chiaki-ng submodule update --init third-party/nanopb third-party/jerasure third-party/gf-complete third-party/curl
```

Everywhere you need CMake 3.24 or newer, Ninja, Python 3 with the `protobuf` package, and `protoc`. SDL3, Dear ImGui and the JSON library are downloaded by CMake. The exact commands CI runs for each platform are in [.github/workflows/build.yml](.github/workflows/build.yml).

**Linux** (Ubuntu 24.04 package names):

```sh
sudo apt install build-essential cmake ninja-build pkg-config protobuf-compiler python3-protobuf \
  libavcodec-dev libavutil-dev libswscale-dev libopus-dev libjson-c-dev libminiupnpc-dev libevent-dev libssl-dev \
  libx11-dev libxext-dev libxrandr-dev libxcursor-dev libxi-dev libxfixes-dev libxss-dev libxtst-dev libxkbcommon-dev \
  libwayland-dev wayland-protocols libdecor-0-dev libegl1-mesa-dev libgles2-mesa-dev libgl1-mesa-dev libdrm-dev libgbm-dev \
  libasound2-dev libpulse-dev libpipewire-0.3-dev libudev-dev libdbus-1-dev libibus-1.0-dev libusb-1.0-0-dev
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build
./build/Farplay
```

**Windows, macOS, iOS and Android** take their libraries from [vcpkg](https://github.com/microsoft/vcpkg) (the manifest is `vcpkg.json`; CI pins the vcpkg revision in the workflow file). Point CMake at vcpkg's toolchain file:

```sh
# Windows, from a "x64 Native Tools" prompt, with the clang-cl that comes with Visual Studio
# ("C++ Clang tools for Windows" in its installer; an older LLVM may be refused by its C++ library)
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=clang-cl -DCMAKE_CXX_COMPILER=clang-cl ^
  -DCMAKE_TOOLCHAIN_FILE=%VCPKG_ROOT%\scripts\buildsystems\vcpkg.cmake -DVCPKG_TARGET_TRIPLET=x64-windows

# macOS
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_OSX_DEPLOYMENT_TARGET=12.0 \
  -DCMAKE_TOOLCHAIN_FILE=$VCPKG_ROOT/scripts/buildsystems/vcpkg.cmake \
  -DVCPKG_TARGET_TRIPLET=arm64-osx -DVCPKG_OVERLAY_TRIPLETS=$PWD/cmake/triplets

# iOS (unsigned; open build/Farplay.xcodeproj in Xcode to run on a device with your own team)
cmake -S . -B build -G Xcode -DCMAKE_SYSTEM_NAME=iOS -DCMAKE_OSX_ARCHITECTURES=arm64 -DCMAKE_OSX_DEPLOYMENT_TARGET=15.0 \
  -DCMAKE_TOOLCHAIN_FILE=$VCPKG_ROOT/scripts/buildsystems/vcpkg.cmake \
  -DVCPKG_TARGET_TRIPLET=arm64-ios -DVCPKG_OVERLAY_TRIPLETS=$PWD/cmake/triplets -DFARPLAY_BUILD_TESTS=OFF

# Android: needs ANDROID_HOME, ANDROID_NDK_HOME (r27 or newer) and VCPKG_ROOT
cd platform/android && ./gradlew assembleRelease
```

`Farplay --connect "name or address"` starts and connects to that (already paired) console right away, which is handy for a desktop shortcut.

Useful when working on the interface: `Farplay --demo home` (also `settings`, `pair`, `stream`, `stream-touch`, ...) shows a screen with made-up data and no console, and `--screenshot file.png` saves it and exits.

## Licence

Farplay is free software under the GNU Affero General Public License, version 3, with the same OpenSSL linking exception as chiaki-ng; see [LICENSE](LICENSE). The libraries and assets it uses and their licences are listed in [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md); the app shows the full texts under Settings > Help and reports > About Farplay > Licences.

"PlayStation", "PS5", "PS4", "DualSense" and "DUALSHOCK" are trademarks of Sony Interactive Entertainment Inc.
