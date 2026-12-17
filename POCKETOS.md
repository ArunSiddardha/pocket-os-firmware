# Pocket OS firmware

This is CrossPoint Reader 2.1.0 with Pocket OS added, for the Xteink X4 Pro only. The Mac service, the build steps and the install guide are in the [pocket-os](https://github.com/ArunSiddardha/pocket-os) repository, which includes this one as `firmware/`. Build it from there.

- The added code is in `src/pocketos/`.
- Changes to CrossPoint's own files are small and sit inside `#ifdef POCKETOS`.
- The build settings are in `platformio.pocketos.ini`.

**Never run `pio run -t upload` for this device.** CrossPoint's partition table differs from the factory one.

Please report problems with Pocket OS there, and not to CrossPoint. Everything else in this repository, including the README, is CrossPoint's.
