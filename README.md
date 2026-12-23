# MediaWerks

MediaWerks is a native audio workstation frontend for [Ardour 9.11](https://ardour.org/) on [Kanso OS](https://github.com/AiLang-Author/Kanso-Operating-System).

The binary is `ardour-ui`, and the application signature is `application/x-vnd.kanso-mediawerks`.

## What it is

Kanso OS is a Linux-kernel-powered fork of Haiku OS. MediaWerks is built in the native BeAPI style: it uses Kanso's application, window, view, interface, and tracker kits directly. Those kits lead down to the OS interfaces and system calls without a GTK, Qt, or other GUI compatibility/adapter layer.

MediaWerks provides the native Kanso UI for Ardour. It includes arrange, mixer, inspector, transport, device/setup, and plug-in views. The Ardour engine remains on the Linux side of the system: the UI links Ardour's `libardour` and uses the Linux audio and host facilities supplied by Kanso, including ALSA/PipeWire audio paths and Linux plug-in hosts.

This is a GUI/engine integration, not a rewritten Ardour engine:

- **Native UI:** BeAPI application and controls, built specifically for Kanso.
- **DAW engine:** prebuilt Ardour 9.11, linked through `libardour`.
- **Audio backend:** Linux audio facilities exposed by Kanso.
- **Plug-ins:** support for VST2, VST3, LV2, LADSPA, and CLAP where available.
- **No adapter GUI:** no GTK or Qt translation layer sits between MediaWerks and BeAPI.

The engine is not a submodule. Ardour uses an upstream release tarball plus a built prefix and is packaged in [Kanso-Ports](https://github.com/AiLang-Author/Kanso-Ports) at `media-sound/ardour`, with the recipe, source tarball, and unsigned `.kpac`.

This repository is the `src/kanso/apps/ardour` snapshot from Kanso-Ports commit `8fea8aefccd7a128a97bc8eab35bb2b8b4f2948f`; the working copy in Kanso-Ports is unchanged.

## Build

On the sandbox, the Makefile defaults match the existing prefix:

```
sh build.sh
```

On another machine, point the build at an installed engine and the Kanso headers:

- `PREFIX` — Ardour install prefix (`lib/ardour9`, headers, pkg-config)
- `SRCROOT` — unpacked Ardour 9.11 source
- `KANSO_FLAT` — Kanso flat BeAPI headers
- `KASEN_HOST` — kasen host headers
- `X11INC` — kanso_x11 headers

`OUT` defaults to `$PREFIX/bin/ardour-ui`.

Video monitoring is not wired. Stock Ardour plays a picture in time with the transport through harvid. Cutting picture in a preview window is a later editor, not this package.

## License

GPL-2.0-only. See `COPYING`. This program links libardour.
