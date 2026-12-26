# Building and testing

One package holds the settings app (`app/`, Enact) and the native service, daemon and home gate
(`service/`, C). `npm run package` in `app/` builds both and runs `ares-package`. Per-component
tests are also listed in [service.md](service.md#tests), [home-key-hook.md](home-key-hook.md#status-and-tests)
and [home-gate.md](home-gate.md#tests); the device end-to-end runner is described in
[`e2e/README.md`](../e2e/README.md).

## Toolchain

On Linux, this tree has been built with Node.js 24.20.0, npm 11.19.0 and GNU Make; the native build needs CMake 3.20 or later. Install the
[webOS Homebrew native toolchain](https://github.com/webosbrew/native-toolchain) for the C service;
the tested SDK reports Buildroot 2025.02.1 and GCC 14.2.0. Download its
`arm-webos-linux-gnueabi_sdk-buildroot` archive for your host, extract it, and run the included
`relocate-sdk.sh`. The [webOS Homebrew setup guide](https://www.webosbrew.org/develop/guides/env-setup/#setup-for-native-app-development)
has the host-specific downloads. Install the [webOS CLI](https://webostv.developer.lge.com/develop/tools/sdk-installation)
so `ares-package` is on `PATH`; it packages the app and service. The official webOS TV web SDK
alone does not supply this native compiler.

```sh
cd app
npm ci
SDK=/path/to/arm-webos-linux-gnueabi_sdk-buildroot npm run package
```

The CMake project in `service/` (`service/cmake/settings.cmake`) defaults `SDK` to
`/opt/arm-webos-linux-gnueabi_sdk-buildroot` and gives a clear error if the compiler or sysroot is
missing. Override `SDK`, or `SYSROOT` (default `$SDK/arm-webos-linux-gnueabi/sysroot`) and `CROSS`
(default `$SDK/bin/arm-webos-linux-gnueabi-`) separately for another layout, in the environment or
as `-D` options to `cmake`. `FIRMWARES` points to unpacked firmware images for
`cmake --build build/service --target check-abi` and the qemu tests only; its default is
`$OPENHOUSE_FIRMWARES`, then `~/Projects/webos-firmwares`. Set `ROOTFS` directly to use one
particular unpacked root filesystem. Normal packaging does not read `FIRMWARES`.

For offline checks, use the native tests (`cmake -S service/test -B build/service-host`,
`cmake --build build/service-host`, `ctest --test-dir build/service-host`; `-DQEMU_TESTS=OFF` on the
first for the policy test and the launcher API checks alone, without the SDK or firmware; the host
needs pkg-config and the GLib development files, `libglib2.0-dev` on Debian and Ubuntu; the
launcher contract test runs every example in `api/launcher-v1.openrpc.json` through the real handlers), `cd app && npm run lint && CI=true npm test`,
the shell suites in `service/scripts/tests/`, and
`python3 -I -m unittest discover -s e2e -p 'test_*.py'`.

The qemu tests run ARM programs against a firmware root file system, whose own `systemctl` and `initctl` would talk to the machine running the test if a path were left at its default (a restart of `memchute` through the host's D-Bus asks polkit for a password). So `ctest` runs every qemu test through `service/test/isolate.sh`, which needs [bubblewrap](https://github.com/containers/bubblewrap) (`bwrap`; Debian and Ubuntu: `apt install bubblewrap`): no network, no `/run` (so no system bus), the file system read-only apart from the test work directory and a private `/tmp`. Configuring the qemu tests fails without `bwrap` (`-DQEMU_TESTS=OFF` does not need it), and a test fails, never runs unisolated, when `bwrap` cannot create namespaces. `test-isolation` checks from inside that the bus socket is absent, only `lo` exists and writes to the work directory succeed while writes to `$HOME` and `/etc` fail. The watcher tests also keep every path the watcher may use under their own test root, and fail when one is outside it.

The launcher API checks in `ctest` ([api/README.md](../api/README.md#how-it-is-checked)):

| Test | Checks | Needs |
| --- | --- | --- |
| `test-launcher-spec` | the OpenRPC file against its meta-schema; examples and contract cases against the schemas | python3 |
| `test-launcher-doc` | `docs/launcher-api.md`: method headings, per-method `errorCode` lists, the methods and error tables, against the spec | python3 |
| `test-launcher-client` | `api/client/` and the copies in `examples/web-launcher/` are what `api/tools/gen-client.py` makes from the spec | python3 |
| `test-launcher-client-js` | the client and the browser mock in node with a fake bridge; every mock reply against the spec | python3, node (skipped when CMake finds no node) |
| `test-launcher-contract` | every example and case through the real handlers | the SDK, qemu-arm, a firmware rootfs |
| `test-launcher-subscribe` | the subscriptions of `listApps`, `listRunning` and `getForegroundApp` with real upstream children and a fake luna-send: first reply, shared upstream, changes, restart, cap, cancel | the SDK, qemu-arm, a firmware rootfs |

`e2e/test_demo_and_schema.py` (in the e2e suite) checks the demo launcher's grid order as the
runner reproduces it (and, with node, against the demo's own code) and the `--api-check` reply
validation. The client and the demo are ES5; lint them with the app's ESLint:
`app/node_modules/@enact/cli/node_modules/.bin/eslint --no-eslintrc -c api/tools/eslint-es5.json api/client/*.js examples/web-launcher/*.js`
(after `npm ci` in `app/`).

## Direct Home launch prototype

The ARM test for [issue #1](https://github.com/rp1231/home-chooser/issues/1) loads an
interposer into a test application manager. It checks that the original launch
callback receives the selected launcher ID, the original caller and parameters,
and the stock request when the selection is unavailable.

```sh
cmake -S service/test -B build/service-sam-test -DSDK=/path/to/sdk -DKEYFILTER_ROOTFS=/path/to/rootfs
cmake --build build/service-sam-test
ctest --test-dir build/service-sam-test -R '^test-sam-hook$' --output-on-failure
```

The QEMU build produces `arm/libhomechooser-sam-hook.so` from the
`homechooser-sam-hook` target and runs the test with the fake LS2 interposer.
The prototype records route decisions in syslog at `LOG_INFO` with the
`HomeChooser DIRECT_HOME_LAUNCH` prefix. On webOS 26 build `11.0.0-6604`,
SAM starts before writable Home Chooser state and the Homebrew Channel boot
hook are available. Automatic activation and actual
Punktfunk playback remain unverified. The app package and boot script leave SAM
startup alone.

## App build, build variables and version

```
cd app
npm install
npm test                # Enact's jest
npm run pack-p          # production build into app/dist
npm run package         # ares-package into build/ipk (git-ignored)
```

The paths of the build machine are variables. Their defaults are one developer's layout; set them on
the `cmake` command line (`cmake -S service -B build/service -DSDK=/opt/sdk`) or in the environment,
which `npm run package` passes through to CMake (read when CMake configures; a `-D` value stays in
the build directory's cache):

| Variable | Default | Used by |
| --- | --- | --- |
| `SDK` | `/opt/arm-webos-linux-gnueabi_sdk-buildroot` | `service/cmake/settings.cmake`, used by `service/cmake/webos-toolchain.cmake`: the webOS buildroot SDK |
| `SYSROOT` | `$SDK/arm-webos-linux-gnueabi/sysroot` | `service/cmake/webos-toolchain.cmake` |
| `CROSS` | `$SDK/bin/arm-webos-linux-gnueabi-` | `service/cmake/webos-toolchain.cmake` (gcc; CMake takes ar and strip from beside it) and `service/test/check-abi.sh` (readelf, nm; `READELF` and `NM` override one tool) |
| `FIRMWARES` | `$OPENHOUSE_FIRMWARES`, else `~/Projects/webos-firmwares` | `service/cmake/settings.cmake`: where `ROOTFS` and `KEYFILTER_ROOTFS` are |
| `ROOTFS` | `$FIRMWARES/04.63.25.01-HE_DTV_W20L_AFAAJAAA/rootfs` (5.6.1) | `cmake --build build/service --target check-abi` |
| `KEYFILTER_ROOTFS` | `$FIRMWARES/04.60.90.01-HE_DTV_W22P_AFADATAA/rootfs` (7.x) | the qemu tests in `build/service-host` |
| `OPENHOUSE_FIRMWARES`, `OPENHOUSE_HYPERVISOR` | `~/Projects/webos-firmwares`, `~/Projects/webos-hypervisor` | `service/scripts/tests/test-real-roundtrip.sh` and `service/scripts/tests/test-minimal-hook.sh`: the firmware roots they try (a root that is missing is skipped) |
| `OPENHOUSE_S23Z_ROOTFS` | under `OPENHOUSE_HYPERVISOR` | the same two scripts: the unpacked S23Z image |

`test-policy` (configured with `-DQEMU_TESTS=OFF`) and the Jest specs need none of them. The cross
build goes to `build/service`, where `app/scripts/stage-service.js` takes the three binaries from.

The version has one source, `"version"` in `app/package.json`. `app/appinfo.json` (what
`ares-package` and the TV read) must carry the same: `npm run check-version`
(`app/scripts/check-version.js`) fails on a mismatch, `npm run package` runs it first, a Jest spec
checks it with the other tests, and `npm version <x.y.z>` rewrites `appinfo.json` through the
`version` script. The native binaries get it from `service/CMakeLists.txt` (`VERSION`, read from
`package.json` unless `-DVERSION` or the environment sets it, compiled in as `HC_VERSION`;
`service/src/version.h` requires it and an empty version fails the build), and the service reports
it as `version` in `status` and `getInfo`. `services.json` has no
version. The ipk's control file is written by `ares-package`, which fills in
`Maintainer: N/A <nobody@example.com>` itself; that placeholder is left as it is.

## Release package

A release is the ipk and the apps-repo manifest, attached to one GitHub release. Set the version with
`npm version <x.y.z>` in `app/` (it updates `appinfo.json`), then:

```
cd app
npm run package           # build/ipk/org.webosbrew.homechooser_<version>_arm.ipk (the only ipk there)
npm run release-manifest  # build/ipk/org.webosbrew.homechooser.manifest.json
```

`app/scripts/release-manifest.py <ipk>` (Python 3, standard library only) writes the manifest next to
the ipk and prints its path. It has the keys of Homebrew Channel's release manifest: `id`, `version`,
`type`, `title` and `appDescription` (the README tagline), `iconUri` and `sourceUrl` (fixed URLs of
the `webosbrew/home-chooser` repository), `rootRequired` (always `true`), `ipkUrl` (the bare file name
of the ipk, relative to the manifest) and `ipkHash.sha256`. It refuses a version that differs between
`appinfo.json` and `package.json`, or an ipk whose name is not `<id>_<version>_*`. Attach both files
to the release; the manifest's hash is of the ipk as built, so do not rebuild the ipk afterwards.

## Releasing

`.github/workflows/build.yml` builds the release package on GitHub. On every push and pull request to `main` it runs the offline tests (the service and launcher API tests with `-DQEMU_TESTS=OFF`, the app's lint and Jest, the e2e runner's unit tests), then builds the ipk and uploads it with its manifest as the `homechooser-release` artifact. The build job downloads the webOS native toolchain (the `openlgtv/buildroot-nc4` `webos-a38c582` release, Buildroot 2025.02.1 and GCC 14.2.0) and the webOS CLI (`webosbrew/ares-cli-rs` 0.7.0, for `ares-package`), each checked against a SHA-256 in the workflow's `env`, and Node.js 24.20.0. Change a pin there together with the version named in [Toolchain](#toolchain).

To release:

1. Set the version with `npm version <x.y.z>` in `app/` and commit it (the commit must be on `main`'s history).
2. Tag that commit `v<x.y.z>` (`git tag v0.1.0 && git push origin v0.1.0`). The build job fails when the tag differs from `v` plus the `version` in `app/package.json`.
3. When the workflow finishes, the repository has a draft release for the tag with the ipk and `org.webosbrew.homechooser.manifest.json` attached. Check them, write the release notes, and publish the draft. The workflow never publishes.

The release job is the only one with `contents: write`. The ipk is not byte-identical between two builds of one commit (Enact stamps a build time into `main.js` as `ilib_cache_id` and `ares-package` keeps file times); the native binaries are. The manifest's hash is of the ipk the workflow attached, so publish that one rather than rebuilding.

Enact copies all of iLib's locale data (83 MB, a 15 MB package) and its CLI has no switch to
limit it for a non-isomorphic build, so `scripts/prune-ilib.js` runs between the build and
`ares-package`. It keeps the top-level data files and the `en`, `und` and `zoneinfo` locale
directories, drops the other locale directories and the character maps, and rewrites iLib's
manifest to the remaining files. The UI strings are English and come from the source and from
Moonstone's own resources. `scripts/prune-fonts.js` then removes Moonstone's bundled font files,
because the TV supplies the fonts its CSS names first
([System font verification](research/system-font-verification.md)); `scripts/check-fonts.js`
checks the result. `scripts/stage-service.js` copies the three binaries from `build/service`, the
three entry scripts from `service/scripts/` (at mode 755) and their `scripts/lib/` helpers into the
service package. The app bundle carries no scripts.

The build targets `chrome 53` (the browser of webOS 4.5) through the `browserslist` entry in
`app/package.json`: Babel turns arrow functions, `const`, classes, spread and `async` into code Chrome 53 runs
(generators stay, Chrome 50 has them), the `@enact/*` packages are transpiled the same way, and core-js
polyfills the missing built-ins for that target. Other `node_modules` (React, ilib) are ES5 already.
`npm run check-es` (part of `npm run package`) parses the built `dist/main.js` with acorn as ES2016 and fails on newer syntax.
Enact leaves the web polyfills (`URL`, `URLSearchParams`, `queueMicrotask`) out of core-js; Chrome 53 has the first
two and the bundle feature-tests the third. `service/scripts/tests/test-*.sh` hold the shell tests (see [Persistence](settings-app.md#persistence)). The Jest tests drive `apply` and `restoreStock` with a fake `rootLuna` for 5.6.1,
6.6.0, 8.3.0, 9.2.1, 10.3.1 and 11.2.0 and assert the payloads.
