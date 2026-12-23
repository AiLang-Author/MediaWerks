# MediaWerks

BeAPI arrange and console for Ardour 9.11 on Kanso. The binary is `ardour-ui`. The signature is `application/x-vnd.kanso-mediawerks`.

This repository is the UI. It links a prebuilt Ardour 9.11 (`libardour` and the private headers in `SRCROOT`). The engine is not a submodule. Upstream Ardour is a release tarball plus a built prefix, and the package already lives in [Kanso-Ports](https://github.com/AiLang-Author/Kanso-Ports) at `media-sound/ardour` (recipe, source tarball, and unsigned `.kpac`).

This tree is the `src/kanso/apps/ardour` snapshot from Kanso-Ports commit `8fea8aefccd7a128a97bc8eab35bb2b8b4f2948f`. The working copy in Kanso-Ports is unchanged.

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
