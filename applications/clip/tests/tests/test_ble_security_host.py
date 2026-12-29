"""Exercise the actual security work handler with a failing Bluetooth stack."""
from pathlib import Path
import shutil
import subprocess

import pytest


@pytest.mark.unit
def test_security_resource_failure_preserves_bonds(tmp_path):
    cc = shutil.which("cc")
    if not cc:
        pytest.skip("host C compiler required")
    source = (Path(__file__).parents[2] / "src/ble.c").read_text()
    start = source.index("static void security_request_handler(")
    handler = source[start:source.index("\n}", start) + 2]
    stub = """
#include <assert.h>
#include <errno.h>
struct k_work;
struct bt_conn { int refs; };
static struct bt_conn peer;
static int error, disconnected, scheduled, erased;
#define BT_ADDR_LE_STR_LEN 32
#define LOG_INF(...)
#define LOG_ERR(...)
#define LOG_WRN(...)
#define bt_addr_le_to_str(dst,buf,n) ((void)(buf))
#define bt_conn_set_security(c,l) error
#define bt_conn_disconnect(c,r) (++disconnected)
#define k_work_schedule(w,t) (++scheduled)
#define ble_clear_bonds() (++erased)
static struct bt_conn *active_conn_ref(void) { peer.refs++; return &peer; }
static void bt_conn_unref(struct bt_conn *c) { c->refs--; }
"""
    main = """
int main(void) {
    error = -ENOMEM;
    security_request_handler(0);
    assert(!erased && !peer.refs && disconnected == 1 && !scheduled);
    error = 0;
    security_request_handler(0);
    assert(!erased && !peer.refs && disconnected == 1 && scheduled == 1);
}
"""
    path = tmp_path / "security.c"
    path.write_text(stub + handler + main)
    binary = tmp_path / "security"
    subprocess.run([cc, "-Wall", "-Werror", str(path), "-o", str(binary)], check=True)
    subprocess.run([binary], check=True, timeout=5)
