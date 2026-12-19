# Prospero Remote 0.1.0 development build

- Upgrade the imported client from unsupported OpenSSL 1.1.1s to the 3.5.10 LTS security release (2026-12-01), with the SHA-256 pinned to `809c73022dfbda5dc7c6c6908cb838d59cbbace61c02f4e6b5cbf0b3c456ca03`.
- Use static PIC libcrypto, the built-in default provider, and explicitly link the pinned archive rather than an arbitrary system libcrypto.
- First APK targets ARM64 and Android 11 or newer (G2). Build a separate native protocol regression target with the same OpenSSL source.
- The Android workflow now builds commits on the Android branch only, when Android files change. It does not run the PS4 host workflow.
- This is a debug-signed test APK, not a public release. A consistent signing key is required for in-place installation across future builds; the ephemeral CI debug key may change. Before uninstalling a test build, save pairing keys through the private export option if needed.
- No claim of real console compatibility or performance until tested on hardware.

Sources: https://openssl-library.org/source/ and https://github.com/openssl/openssl/releases/tag/openssl-3.5.10. The archive checksum was cross-checked against release asset metadata and the OpenSSL_jll packaging manifest.
