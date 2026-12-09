# Add a Custom AT Command

The walkthrough for extending the [AT command protocol](../protocol/index.md)
from the firmware side. It is quoted from the real source; when the source
disagrees, the source wins.

## Appendix F: Extending the Protocol — Adding a New AT Command

This is the copy-paste walkthrough for adding a new command to the firmware.
Example: a hypothetical `AT+PING` that returns `{"ok":true,"data":{"pong":true}}`.

All commands are registered in `applications/clip/src/at_commands.c`, inside
`at_commands_register()`. There is no array — each command is a
`static const struct at_command` registered individually with
`at_server_register_cmd()`.

**Handler signature** (`applications/clip/include/at_server.h`):

```c
typedef int (*at_cmd_handler_t)(struct at_cmd_ctx *ctx, char *response, size_t len);
```

- `ctx->name` / `ctx->type` / `ctx->args` carry the parsed command (args is
  the raw string after `=`, or NULL).
- The handler writes the JSON response (and trailing `\n`) into `response`
  and returns the number of bytes written; return an `AT_ERR_*` code
  (e.g. `AT_ERR_PARAM`, `AT_ERR_NOMEM`) on failure — the server then sends
  the error JSON itself.

**1. Write the handler** (anywhere above `at_commands_register()`):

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

For responses with a `"msg"` or dynamic `"data"`, prefer the existing helper
`create_json_response(bool success, const char *message, const char *data_json, char *response, size_t len)`
(it builds `{"ok":true|false}` plus optional `,"msg":"..."` and `,"data":<raw json>`
— pass `data_json` as a rendered JSON fragment string).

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
`AT_CMD_QUERY`, `AT_CMD_EXEC` — see `at_server.h`), `handler`.

**3. Build, flash, test:**

```sh
west build --build-dir build-clip --board clip/nrf5340/cpuapp applications/clip
west flash --build-dir build-clip && nrfutil device reset   # --reset does NOT work on this board
python applications/clip/tests/tools/ble_terminal.py        # then type PING or AT+PING
```

`ble_terminal.py` auto-prepends `AT+` if the input doesn't already start with
`AT+`, so `PING` and `AT+PING` are equivalent. The same command also works
over UDP (`udp_terminal.py`) and USB CDC since all transports feed one AT
server.

**4. Document it** in this file — add the full command section under 3.3.x of `docs/protocol/at-commands.md`
and a row in the [Appendix A](../protocol/at-commands.md#appendix-a-complete-command-reference) quick reference table, in the same PR.
