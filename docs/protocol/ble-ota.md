---
description: "Firmware update over BLE for apps that implement it themselves: the mcumgr SMP service of the reSpeaker Clip, the image slots, upload and reset."
---

# BLE OTA for Client Developers

Firmware update over BLE for apps that implement it themselves: the mcumgr SMP
service the running app exposes, what the board's overwrite-only MCUboot means
for the client, and which artifact to upload. Host-side procedures are in the
[Firmware Upgrade guide](../guide/firmware-update.md).

## Appendix G: BLE OTA for Client Developers

For mobile apps implementing in-app firmware update.

**Transport.** The running application exposes the standard mcumgr SMP
service over BLE (`CONFIG_NCS_SAMPLE_MCUMGR_BT_OTA_DFU=y` in
`applications/clip/prj.conf`, which selects Zephyr's `MCUMGR_TRANSPORT_BT`):

- Service UUID: `8D53DC1D-1DB7-4CD3-868B-8A527460AA84`
- Characteristic (write + notify): `DA2E7828-FBCE-4E01-AE9E-261174997C48`

Speak plain mcumgr/SMP (CBOR-encoded image management group) over that
characteristic — the same protocol `mcumgr` / `newtmgr` clients use.

**No bootloader reboot needed.** Image upload happens into the secondary slot
while the application keeps running. The device is dual-image
(`CONFIG_MCUMGR_GRP_IMG_UPDATABLE_IMAGE_NUMBER=2`): image 0 = application
core, image 1 = network core.

**Swap semantics — important.** This board's MCUboot runs in **overwrite-only
mode** (`MCUBOOT_MODE_OVERWRITE_ONLY` is the board default in
`boards/seeed/clip/Kconfig.sysbuild`). That means:

- There is **no image-test / image-confirm / automatic revert**. The classic
  mcumgr "test then confirm" dance does not apply.
- After upload completes, send the mcumgr reset (OS group) — on reboot
  MCUboot overwrites the primary slot with the new image and boots it
  **immediately and unconditionally**. A bad image cannot roll back.

**Which artifact to upload:**

- `clip-<ver>-ota.zip` (the sysbuild `dfu_application.zip`) — multi-image
  package containing app core **and** network core images. Preferred.
- `clip-<ver>-signed.bin` — application-core image only.

Both are attached to each GitHub Release. Host-tool procedures (mcumgr CLI,
nRF Connect, USB serial DFU fallback) are covered in
[Firmware Upgrade](../guide/firmware-update.md).
