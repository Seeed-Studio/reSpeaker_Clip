# Lua 5.5.0 Interactive REPL (with Clip Hardware Bindings)

An interactive **Lua 5.5.0** scripting REPL (`lib/lua`, `CONFIG_LUA=y`) running over the charging base USB CDC port, with a built-in `clip` hardware module so you can draw on the OLED, buzz the haptic motor, and read the NPM1300 battery sensor live from Lua without recompiling C code.

## Built-in `clip` Module API

| Function | Description |
|---|---|
| `clip.oled_clear()` | Clear the 88x48 OLED framebuffer |
| `clip.oled_header(title)` | Draw a title row and horizontal divider |
| `clip.oled_row(row, text)` | Draw text on row `0`, `1`, or `2` below the header |
| `clip.oled_text(x, y, text)` | Draw 5x7 text at pixel `(x, y)` |
| `clip.oled_flush()` | Push the framebuffer to the CH1115 OLED |
| `clip.buzz([ms])` | Pulse the haptic motor (default `60` ms, capped at `400` ms) |
| `clip.battery()` | Returns `voltage_mv, current_ma, temp_c` from the NPM1300 |
| `clip.uptime()` | Returns system uptime in milliseconds |
| `clip.sleep(ms)` | Sleep for `ms` milliseconds |
| `clip.chip_id()` | Returns the 8-hex-digit nRF5340 FICR chip ID |

## Build

Prerequisites: an NCS v3.3.0 workspace with the board's MCUboot patches applied (see [Build the firmware](../../README.md#build-the-firmware)).

```sh
source ~/ncs/v3.3.0/zephyr/zephyr-env.sh
export ZEPHYR_EXTRA_MODULES=$(pwd)

west build --build-dir build-lua --pristine --board clip/nrf5340/cpuapp samples/lua_repl
```

## Flash & Run (Charging Base USB)

```sh
clip.dfu build-lua/lua_repl/zephyr/zephyr.signed.bin
```

Open the USB serial console (`clip.dfu --ports`) and type Lua interactively:

```lua
> print(_VERSION, clip.chip_id())
Lua 5.5	9383828B
> mv, ma, tc = clip.battery(); print(mv, ma, tc)
4238	-12	26
> clip.oled_clear(); clip.oled_header("LUA LIVE"); clip.oled_row(0, mv.." mV"); clip.oled_flush()
> clip.buzz(80)
```

## Return to Official Firmware

```sh
clip.dfu clip-v1.0.0-production-signed.bin
```
