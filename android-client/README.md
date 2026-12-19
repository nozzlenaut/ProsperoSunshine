# Android Remote Play client (review branch)

This directory contains the independent Android client project alongside the existing PS4 Sunshine host. The PS4 host is not changed by the import.

- Source: [gameblabla/chiaki-up](https://github.com/gameblabla/chiaki-up)
- Upstream commit: [`86e38bfba0c942da2a05b2e1e175f53dbfad0cc4`](https://github.com/gameblabla/chiaki-up/commit/86e38bfba0c942da2a05b2e1e175f53dbfad0cc4)
- Exact upstream Git tree: `07872c7fe87754c832f018a16f3dae27c4b77090`
- Source location: [chiaki-up/](chiaki-up/)
- License: upstream [AGPL-3.0 / OpenSSL permission](chiaki-up/COPYING), with all upstream notices and dependency pins retained.

The imported source tree is byte-for-byte identical to the pinned upstream Git tree (including executable modes, symlinks and six Git submodule pins). The repository-root `.gitmodules` maps those same submodules to their new paths. The client and host are independent programs; their licenses and build flows remain separate.

**Review only:** no client code changes, new build workflow, signing key, APK or release are introduced here. The Android application still has upstream's name and package ID. Do not assume it has been tested on firmware 14.02 or on the G2.

## Checkout for a future baseline build

```sh
git clone --branch chiaki-up-android https://github.com/nozzlenaut/ProsperoSunshine.git
cd ProsperoSunshine
git submodule update --init --recursive
cd android-client/chiaki-up/android
./gradlew :app:assembleDebug
```

The imported build specifies JDK 17, Gradle 8.13, compile/target SDK 35, min SDK 30, CMake 3.22.1 and NDK 29.0.14206865. Maven, Android SDK/NDK and native dependency downloads must be available. This is a future baseline procedure, not a claim that a build has passed.

See [REVIEW.md](REVIEW.md) for the prioritized review and proposed hardware tests. Start with a native Remote Play session on the PS4 with the Sunshine payload stopped; do not run both capture services together.
