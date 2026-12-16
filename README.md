<div align="center">

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/logo-dark.svg">
  <img src="docs/logo-light.svg" alt="connectyourpro" width="440">
</picture>

**All-in-one Nintendo Switch 1/2 Pro Controller on PC solution**

[![Downloads](https://img.shields.io/github/downloads/KW0j/connectyourpro/total?label=downloads&color=e63b3b&style=flat-square)](https://github.com/KW0j/connectyourpro/releases)
[![Latest release](https://img.shields.io/github/v/release/KW0j/connectyourpro?label=latest&color=2f81f7&style=flat-square)](https://github.com/KW0j/connectyourpro/releases/latest)
[![License](https://img.shields.io/badge/license-MIT-3dc96b?style=flat-square)](LICENSE)

[Download](https://github.com/KW0j/connectyourpro/releases/latest) · [Website](https://connectyour.pro) · [FAQ](#faq) · [Contact](mailto:hello@connectyour.pro)

</div>

---

connectyourpro activates the Nintendo Switch 2 Pro Controller on Windows and presents either generation to supported games as an Xbox 360 (XInput) or DualShock 4 controller.

**Hotfix 1.3.1** — Fixes reversed yaw in DSU games over USB and Bluetooth. The 3D preview keeps its existing orientation. [Release notes](https://github.com/KW0j/connectyourpro/releases/tag/v1.3.1)

**New in 1.3.0** — Tune stick dead zones, preview gyro movement in 3D and map GL, GR, ZL and ZR. [Release notes](https://github.com/KW0j/connectyourpro/releases/tag/v1.3.0)

## Features

- **Switch 2 Pro Controller** over **USB** and **Bluetooth**
- **Switch 1 Pro Controller** over **USB** and **Bluetooth**
- Built-in activation based on [procon2tool](https://handheldlegend.github.io/procon2tool/)
- Shows up in games as **Xbox 360 (XInput)** or **DualShock 4** - switchable in the app
- **Live controller test view**
- **Button remapping** — Map ZL and ZR on both models. On Switch 2 Pro, bind GL and GR to controller buttons, keyboard shortcuts or programs.
- **Stick calibration** — Center both sticks and adjust each dead zone independently. [Calibration guide](https://connectyour.pro/guide.html#stick-drift)
- **DSU server** (Cemuhook protocol) - gyro and accelerometer for Dolphin, Cemu and other emulators with Pro Controller 2 over USB or Bluetooth LE. Enable **Motion & rumble → Gyro (DSU)** and connect the emulator to `127.0.0.1:26760`.

## Updates

Starting in 1.3.0, the app checks [the latest version number](https://connectyour.pro/version.txt) once at startup. When a newer version is available, a dismissible notice links to the website. Downloads and installation remain manual. The app works offline.

## Installation

1. Grab **connectyourpro-setup** from the
   [latest release](https://github.com/KW0j/connectyourpro/releases/latest).
2. Run it - the installer also sets up the [ViGEmBus](https://github.com/nefarius/ViGEmBus)
   driver (required for virtual gamepads) if it's not present.
3. Launch connectyourpro, pick your controller, connection and output type, hit **Connect**.

Minimize the window to keep playing with connectyourpro in the Windows notification area.
Click its tray icon to reopen the window, or right-click and choose **Exit** to stop the app.
For a separate debug console, launch `connectyourpro.exe -debug`.

If a game detects both your Nintendo controller and the emulated pad, plug in the
controller and select **Hide connected Nintendo controllers from games with HidHide**
in setup (Windows x64). Setup allows the installed connectyourpro executable to read
the physical controller and hides its gamepad interface from other applications.
Reconnect the pad after setup, select Xbox 360 in connectyourpro, then restart the game.
If Windows requests a reboot, restart before testing.

For another controller or USB port, run **Configure game compatibility** from the
connectyourpro Start menu folder with the pad connected. Hiding also applies while
connectyourpro is closed. **Restore Nintendo controllers** removes the rules added by
connectyourpro. Uninstalling connectyourpro runs the same cleanup and leaves the
shared HidHide driver installed.

### Bluetooth notes

- **Pro Controller 2**: do **not** pair it in Windows settings. Pick Bluetooth in the app,
  press Connect, then hold the controller's SYNC button until the LEDs sweep - the app
  finds it by itself. Bluetooth on the ProCon 2 is experimental and has noticeably more
  input lag than USB.
- **Pro Controller 1**: pair it in Windows Bluetooth settings first, then press Connect.

## Building from source

Install Visual Studio 2022 with Desktop development with C++, a Windows SDK, CMake 3.21+ and Ninja. Run the command below from the repository root. For a standalone Build Tools installation set `CYP_VS_ROOT` to its directory, or use an x64 Developer Command Prompt.

```bat
build_release.bat
```

The script runs the controller mapping and DSU loopback tests. With ViGEmBus installed, run `build\controller_tests.exe --driver` to verify virtual device creation, input updates and removal. User settings are saved in `%LOCALAPPDATA%\connectyourpro\connectyourpro.ini`. The first launch imports a previous INI from the working directory or the executable directory.

The executable lands in `build\testapp.exe`. The installer script lives in
`installer\connectyourpro.iss` (Inno Setup 6; drop the ViGEmBus setup exe into
`installer\redist\ViGEmBus_Setup.exe` and run `installer\fetch-hidhide.ps1` before compiling).

## FAQ

**The "Pro Controller" entry in Windows game controllers shows random button clicks.**

That's the *physical* controller - after activation it speaks a protocol Windows doesn't
understand, so the built-in test panel can show spurious input. If the game also
reads that device, enable the optional HidHide integration under Installation.

**The controller stopped connecting at all.**

These controllers have a built-in cooldown: too many connect attempts in a short time and
they sulk for a few minutes. Wait a bit and try again.

**No input after Connect (USB).**

Unplug the cable, plug it back in, press Connect again. As a last resort the app has a
fallback button that opens procon2tool in the browser.

**Does it work with Steam?**

Yes - Steam sees the virtual Xbox 360 / DS4 gamepad like any other controller.

## Credits

- Based on [joycon2cpp](https://github.com/TheFrano/joycon2cpp) by **TheFrano** -
  the original Switch 2 BLE research and implementation this project grew from. many thanks, amazing work!!
- [procon2tool](https://handheldlegend.github.io/procon2tool/) by **HandheldLegend** -
  the USB activation sequence.
- **[@german77](https://github.com/german77)** - Joy-Con 2 notification layout research.
- [ViGEmBus](https://github.com/nefarius/ViGEmBus) by **Nefarius Software Solutions** -
  virtual gamepad driver.
- [Dear ImGui](https://github.com/ocornut/imgui) - UI.
- dekuNukem's [Nintendo Switch Reverse Engineering](https://github.com/dekuNukem/Nintendo_Switch_Reverse_Engineering)
  docs - Switch 1 Pro Controller protocol.

## License

[MIT](LICENSE). This project is not affiliated with, endorsed by, or sponsored by
Nintendo. "Nintendo Switch" and "Pro Controller" are trademarks of Nintendo.
