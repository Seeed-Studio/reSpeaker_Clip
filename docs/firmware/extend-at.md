---
description: "Add a custom AT command to the reSpeaker Clip firmware: the handler contract, a worked example, the tests, and how to keep the clients in step."
---

# Add a Custom AT Command

How to extend the [AT command protocol](../protocol/index.md) from the firmware
side: the contract a handler has to keep, a walkthrough, how to verify the
command on the device, and what else to update so the existing clients keep
working. Everything below is quoted from the real source; when the source
disagrees, the source wins.

## The contract

- **One place registers commands**: `at_commands_register()` in
  `applications/clip/src/at_commands.c`. Each command is a `static const
  struct at_command` handed to `at_server_register_cmd()` — 36 are registered
  today, 48 fit.
- **The server owns the grammar.** `at_server.c` parses `AT+NAME` (EXEC),
  `AT+NAME=args` (SET) and `AT+NAME?` (QUERY) and rejects a form the command
  did not register. The handler receives `ctx->args` already split off.
- **Answers are JSON** — `{"ok":true,"data":{...}}` or
  `{"ok":false,"msg":"..."}` — with no numeric codes and no request id. The
  same bytes go out over BLE, UDP and USB; the server routes an answer back to
  the transport the command arrived on.
- **Limits**: a command is at most 255 bytes, a response at most 1024 bytes,
  and the server keeps a queue of 10 commands which it handles one at a time.

The handler signature (`applications/clip/include/at_server.h`):

```c
typedef int (*at_cmd_handler_t)(struct at_cmd_ctx *ctx, char *response, size_t len);
```

- `ctx->name`, `ctx->type` and `ctx->args` carry the parsed command (`args`
  is the raw string after `=`, or `NULL`).
- The handler writes the JSON response and its trailing `\n` into `response`
  and returns the number of bytes written — or an `AT_ERR_*` code, in which
  case the server sends the error JSON itself.

| Code | Message the server sends |
|------|---------------------------|
| `AT_ERR_PARAM` | `Invalid parameter` |
| `AT_ERR_STATE` | `Invalid state` |
| `AT_ERR_NOMEM` | `Out of memory` |
| `AT_ERR_STORAGE` | `Storage error` |
| `AT_ERR_NOT_FOUND` | `Not found` |
| `AT_ERR_NOT_ALLOWED` | `Not allowed` |

A handler that wants its own message returns
`create_json_response(false, "Missing mode value", NULL, response, len)`
instead — that is how the shipped commands phrase their errors.

## Rules for a handler

- **Validate before use.** A session id, a file name or an address that comes
  in through `ctx->args` is checked before it reaches the storage, the file
  system or a transfer.
- **Never interpolate raw input into JSON.** `snprintf(..., "{\"echo\":\"%s\"}",
  ctx->args)` breaks on a quote in the argument. Copy user strings through
  `json_escape_string()` in `at_commands.c`, as the device-name commands do.
- **Do not block.** The AT server is the lowest-priority application thread; a
  slow handler delays every other command. Long work belongs on its own
  thread, coordinated through `volatile` flags and semaphores — a plain `bool`
  read on another thread can be cached by the compiler across the whole
  bring-up.
- **Add, do not change.** The phone app, the SDKs and the tools depend on the
  existing response shapes; a new field is fine, a renamed one is not.

## Walkthrough: `AT+PING`

A connectivity test that answers `{"ok":true,"data":{"pong":true}}`.

**1. Write the handler** — anywhere above `at_commands_register()`:

```c
/* PING - connectivity test */
static int cmd_ping_handler(struct at_cmd_ctx *ctx, char *response, size_t len)
{
    int n = snprintf(response, len, "{\"ok\":true,\"data\":{\"pong\":true}}");
    if (n < 0 || n >= len - 2) {
        return AT_ERR_NOMEM;
    }
    response[n] = '\n';
    return n + 1;
}
```

For responses with a `"msg"` or a dynamic `"data"`, prefer the existing helper
`create_json_response(bool success, const char *message, const char *data, char *response, size_t len)`
(it builds `{"ok":true|false}` plus optional `,"msg":"..."` and `,"data":<raw
json>` — pass `data` as a rendered JSON fragment string).

**2. Register it** in `at_commands_register()`:

```c
    /* PING - connectivity test */
    static const struct at_command ping_cmd = {
        .name = "PING",
        .flags = AT_CMD_EXEC,
        .handler = cmd_ping_handler,
    };
    err = at_server_register_cmd(&ping_cmd);
    if (err) return err;
```

`struct at_command` fields in order: `name`, `flags` (`AT_CMD_SET`,
`AT_CMD_QUERY`, `AT_CMD_EXEC` — see `at_server.h`), `handler`. A form the
flags do not include is rejected before the handler runs, so register
`AT_CMD_EXEC` too when the handler should answer a friendly usage message to
the bare command.

**3. Build and flash** (first time on this machine: [Build and Flash](build.md)
— the toolchain and the board's MCUboot patches):

```sh
west build --build-dir build-clip --board clip/nrf5340/cpuapp applications/clip
west flash --build-dir build-clip && nrfutil device reset   # --reset does NOT work on this board
python applications/clip/tests/tools/ble_terminal.py        # then type PING or AT+PING
```

## Verify on the device

"A clean compile" is not "works on the device". Send the new command — its
working form and its error forms — over **all three transports** and check
that the answer is the same string byte for byte:

| Transport | Tool | Preparation |
|-----------|------|-------------|
| BLE | `applications/clip/tests/tools/ble_terminal.py` | The device advertising; `PING` and `AT+PING` are equivalent |
| Wi-Fi | `udp_terminal.py` | `AT+WIFI=on` over BLE, join `ClipAP_XXXX` (the password comes from `AT+WIFI?`) |
| USB | `serial_terminal.py` | `AT+USB=on` first; then the CDC port |

Then confirm that nothing else regressed — `AT+GSTAT`, `AT+MODE?` and
`AT+VERSION` — and that the build stays within the image budget:
`build-clip/clip/zephyr/zephyr.signed.bin` must be at most 950 272 bytes in
both variants, with zero compiler warnings.

## Keep the clients in step

- **This documentation**: add the command, under its group, to the
  [AT command reference](../protocol/at-commands.md) and a row in its
  [quick-reference table](../protocol/at-commands.md#appendix-a-complete-command-reference),
  in the same change.
- **The Python SDK** (`sdk/`) and the **mobile SDKs** (`mobile/sdk/`) if the
  command should be reachable from them: read the registry first, then add the
  wrapper, then its test.
- **AI coding agents**: the repository ships two skills for exactly this —
  `skills/clip-dev` for the firmware (build, flash, the protocol rules, the
  validation) and `skills/clip-sdk` for the Python SDK. Point the agent at
  them before it edits anything.

## If it goes wrong

The command is additive, so the usual recovery is enough: re-flash over USB
serial DFU or BLE OTA with a known-good image — see
[Firmware Update](../guide/firmware-update.md).
