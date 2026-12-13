# OLED display

The Clip uses the CH1115 display on I2C2. Device-tree ownership is in
`boards/seeed/clip/clip_nrf5340_cpuapp.dts`; runtime code is under
`applications/clip/src/display.c` and UI modules.

Use `AT+BRIGHTNESS=<0-255>` for the supported user setting. Keep production UI
updates short and avoid synchronous I2C or full-screen redraw loops in
recording/transfer timing paths. For test firmware, follow the existing
`tests/clip` OLED test commands rather than adding application-only probes.

## Conventions

- States are `enum ui_state`; other threads post `display_post_event()` and
  never render or flush themselves.
- While a recording runs the screen shows ten seconds of bars that follow the
  voice, then one still dot: no periodic redraw (power). An elapsed-time
  display beside the dot was tried and withdrawn.
- A prompt is two lines under the exclamation mark, at most 13 characters
  each: `display_post_error(headline, reason)` also plays the alert
  vibration, `display_post_notice()` does not (what the phone asked for, and
  the shutdown). The exclamation mark and the power icon on the power-off
  screen are wanted; do not drop them.
- The button's gestures are product behaviour and stay as they are: hold and
  release to start, hold to stop, click for a bookmark or the status,
  double-click to pause and resume, hold 3 s for the power-off screen.

