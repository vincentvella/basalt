# Monocypher 4.0.2, vendored

Ed25519 signature checking and SHA-512, for verifying JavaScript updates
(`core/UpdateManifest.cpp`). One implementation for all three desktops, rather
than CryptoKit, CNG and OpenSSL disagreeing.

- Source: https://monocypher.org/download/monocypher-4.0.2.tar.gz
- SHA-512 of that tarball, as published beside it:
  `bf275d4c53ff94af6cdc723a4e002e9f080f4d1436c86c76bb37870b34807f1d7b32331d8ff8a1aeb369e946f3769021e03e63efac25b82efc5abf54dc084714`
- Files: `src/monocypher.{c,h}` and `src/optional/monocypher-ed25519.{c,h}`,
  unmodified. Licence: BSD-2-Clause or CC0-1.0, at your choice (`LICENCE.md`).

To update, replace the four files from a newer release and re-run the core
unit suite; `tests/test_update_manifest.cpp` checks signatures made by Node.
