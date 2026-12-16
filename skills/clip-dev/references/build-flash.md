# Build, flash, and release

Use NCS v3.3.0 on `main`:

```sh
source ~/ncs/v3.3.0/zephyr/zephyr-env.sh
export ZEPHYR_EXTRA_MODULES="$PWD"
west build --build-dir build-clip --board clip/nrf5340/cpuapp applications/clip
```

Use `--pristine` after Kconfig, devicetree, sysbuild, partition, or board-level
changes. The board supplies MCUboot, IPC radio, Wi-Fi, signing keys, and static
partition defaults through `boards/seeed/clip/Kconfig.sysbuild`; applications do
not normally need their own sysbuild configuration.

The NCS tree must carry the board's five MCUboot patches (`patches/mcuboot/`):
without them the build still succeeds, with a bootloader that has no OLED UI,
enters recovery on a long press even on battery, and cannot erase the card or
the settings. Check with `git -C ~/ncs/v3.3.0/bootloader/mcuboot status --short`
(eight lines: six modified, two new) and apply them with the loop in
`docs/firmware/build.md` ("The MCUboot patches") — again after a fresh NCS
install or a `west update` that moved `bootloader/mcuboot`.

## Images

```sh
# Debug image
west build --build-dir build-clip --pristine --board clip/nrf5340/cpuapp applications/clip

# Production image, console/log backend disabled
west build --build-dir build-clip-prod --pristine --board clip/nrf5340/cpuapp \
  applications/clip -- -DSNIPPET_ROOT=$(pwd)/applications/clip -DSNIPPET=production
```

Flash with `west flash --build-dir <dir> && nrfutil device reset`. Use
`west flash --build-dir <dir> --recover` only when necessary: it erases the
device, including both cores. Build and flash the network core as part of the
sysbuild image when validating BLE.

Release artifacts come from the tag-triggered `release.yml` (the 8 files:
debug and production merged HEX, `merged_CPUNET.hex`, OTA ZIP and signed
binary). For a local export, copy the block "Manual local export" from
`docs/firmware/release.md`; there is no release script in the repository.
