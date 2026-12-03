# TabLink (stage 1 preview)

Use a Galaxy Tab as a second monitor for a Windows on ARM laptop, with S Pen pressure, tilt and hover.
Free and open source. The tablet side is a web page in Chrome, so there is nothing to install on the tablet.

## What's in this folder

| File | What it is |
|---|---|
| `start-tablink.bat` | Double-click this to run TabLink (keeps the window open if something goes wrong) |
| `tablink.exe` | The PC program, native ARM64 |
| `x64/tablink.exe` | Same program for regular Intel/AMD PCs |
| `source/` | All the source code and the build script |

## One-time setup

### 1. Add a virtual monitor (on the laptop)
Windows needs to think a second monitor is plugged in.

1. Download the installer from https://github.com/VirtualDrivers/Virtual-Display-Driver/releases and install it.
2. In **Settings > System > Display** you should now see a second display. Choose **Extend these displays**.
3. Set that display to the same shape as your tablet (16:10), for example **2560 x 1600** or **1920 x 1200**.
   Scale (e.g. 150%) is up to you; it changes how big things look on the tablet.

If the driver won't load on Windows 11 24H2 or later, its own documentation explains enabling test signing.

### 2. Get adb for USB (on the laptop)
1. Download **SDK Platform-Tools for Windows** from https://developer.android.com/tools/releases/platform-tools
2. Unzip it and put the `platform-tools` folder inside this TabLink folder (so you have `TabLink\platform-tools\adb.exe`).

### 3. Turn on USB debugging (on the tablet)
1. **Settings > About tablet > Software information**, tap **Build number** 7 times.
2. **Settings > Developer options**, turn on **USB debugging**.
3. Plug the tablet in. When it asks **Allow USB debugging?**, tick **Always allow** and tap **Allow**.

## Every time

1. Plug the tablet into the laptop with a USB cable.
2. Double-click `start-tablink.bat`. Allow it through the firewall if Windows asks (needed for Wi-Fi only).
3. Wait for `USB: tablet linked`.
4. On the tablet, open **Chrome** and go to **http://localhost:47600**, then tap **Start**.

Tip: in Chrome's menu, **Add to Home screen** gives you a full-screen TabLink icon.

## Using Wi-Fi instead of USB

Chrome only allows fast video decoding on "secure" pages. `localhost` over USB counts; a Wi-Fi address does not yet.
Until a later stage fixes this properly:

1. On the tablet open `chrome://flags/#unsafely-treat-insecure-origin-as-secure`
2. Type the Wi-Fi address TabLink prints (for example `http://192.168.1.20:47600`), set it to **Enabled**, tap **Relaunch**.
3. Open that address in Chrome.

On campus Wi-Fi the devices often can't see each other. Turn on **Mobile hotspot** on the laptop and connect the tablet to it.

## Options

Run from a terminal, e.g. `tablink.exe --fps 30 --height 1200`:

| Option | Meaning |
|---|---|
| `--list` | Show monitors and their numbers |
| `--monitor N` | Stream monitor N (default: the extra/virtual one) |
| `--fps N` | Frame rate cap, default 60 |
| `--bitrate N` | Megabits per second, default 15 |
| `--height N` | Shrink the stream to N pixels tall (less lag, softer picture) |
| `--software` | Skip the hardware encoder |
| `--no-input` | View only |
| `--no-adb` | Don't manage USB automatically |

On the tablet, open `http://localhost:47600/?stats` to see frame rate and bitrate in the corner.

## What works in this preview

- Second screen over USB (or Wi-Fi with the Chrome setting above)
- S Pen: pressure, tilt, hover, side button (acts as the pen barrel button, usually right-click)
- Touch with multiple fingers; palm rejection while the pen is near the screen
- Mouse cursor from the laptop shown on the tablet

## Troubleshooting

- **"USB: no tablet found yet" forever:** run `platform-tools\adb devices` in a terminal. If the tablet is missing,
  Windows may need an ADB driver for Samsung devices. Try another cable/port first, and check the tablet's USB prompt.
  Wireless debugging (Developer options) is a backup.
- **Laggy:** try `--height 1200` or `--fps 30`. The PC window prints encode time per frame every 5 seconds;
  if that number is above ~15 ms, the encoder is the bottleneck.
- **Pen is offset from the cursor:** tell me. That's a scaling bug I need to fix.
- **SmartScreen warning:** the program isn't code-signed. Click **More info > Run anyway**.

## Building from source

`source/tools/build.sh` cross-compiles both .exe files on Linux using Zig (`pip install ziglang`).
