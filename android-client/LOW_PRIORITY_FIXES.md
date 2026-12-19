# Low priority passes — Prospero Remote

All source-only. No compilation, workflow dispatch, APK generation or device test was performed.

## Pass 1: Handheld UX
- Physical-controller presence, not just a recent button press, suppresses full touch controls by default. Explicit in-session override remains available; touchpad-only mode is preserved. The settings switch can turn automatic hiding off.
- Android Back or Menu opens a session dialog for pause/resume, reconnect, touch controls, touchpad and exit. Pause disconnects the Remote Play transport; it does not pause the game on the console. The session also has a touch-accessible menu when its overlay is visible.
- Console cards can receive focus; overflow and aspect ratio buttons have accessibility labels. The last registered console still present in the list can be connected from the main menu. This does not silently connect, persist an obsolete IP address, or bypass standby prompts.

## Pass 2: Private pairing data
- Export uses the Android document picker after a plaintext pairing-key warning. No cache-based export file or exposed cache provider path remains. Import reads at most 1 MiB off the UI thread, closes the stream, validates envelope, key lengths and host counts, and merges only new records in a Room transaction. Existing console IDs and manual IP associations are preserved. Parser exceptions are not logged or shown verbatim.
- Disabled app backup and explicitly excluded app data from Android 12+ cloud backup/device transfer. Sharing diagnostic logs requires a warning. Removed protocol payload, session ID, request/response header and MAC dumps from stream and pairing logs. Logs can still contain host identities/network addresses and must be treated as private.
- Pairing keys remain in the app-private Room database; no risky database migration or Keystore retrofit before the first baseline build. Export is intentionally plaintext/portable and does not include stream quality preferences.

## Pass 3: Independent Android build
- Product label: Prospero Remote. Android application ID: com.nozzlenaut.prosperoremote. Original Java/Kotlin namespace stays com.gameblabla.chiaki for JNI compatibility; provider authority derives from the application ID.
- Gradle 8.13 distribution is checksum-pinned, JDK 17, AGP 8.11.1 and Kotlin Gradle plugin 2.2.21 are in the documented compatibility ranges. Kotlin source/API level remains 1.9 for existing annotation processors. This combination remains uncompiled. SDK/build tools 35, NDK 29.0.14206865 and CMake 3.22.1 are retained. CMake uses pinned native dependencies rather than accidentally finding system libraries.
- The Android-only bootstrap script reads the vendored submodule URLs and actual gitlink SHAs from HEAD. It checks out Oboe, nanopb, Jerasure and GF-Complete without altering Sunshine's root submodule configuration.
- Android workflow is manual only and restricted to the Android branch. The PS4 host and its workflow are unchanged. GitHub requires manual workflow definitions on the default branch before they are discoverable/dispatchable through Actions; do not merge or initiate a build until approved.
- Existing local release signing uses all four local.properties values or fails clearly; no private key is committed. Debug CI keys are ephemeral. Use a persistent signing key and increment versionCode for update-compatible releases.
- **Public-release gate:** upstream OpenSSL 1.1.1s is unsupported. Replace with a verified current LTS archive/hash and run registration/session crypto regressions before public distribution. Keep the first build as a local development checkpoint. Validate source-offer/licensing obligations and package signatures before publishing.

## Running later (only after approval)
From a clone of the Android branch on a Linux workstation with JDK 17, Android SDK command line tools and a compatible Python/protoc:

    bash android-client/scripts/bootstrap-submodules.sh
    sdkmanager "platforms;android-35" "build-tools;35.0.0" "ndk;29.0.14206865" "cmake;3.22.1"
    cd android-client/chiaki-up/android
    ./gradlew --no-daemon :app:assembleDebug

APK: app/build/outputs/apk/debug/. Initial smoke tests: install alongside Chiaki-Up, pair PS4 on LAN, test G2 input and motion, connect/disconnect/launch games, repeat during network hiccups and background/foreground, test import/export plus negative inputs, and compare measured FPS/latency at fixed settings. Test PS5 separately if available.
