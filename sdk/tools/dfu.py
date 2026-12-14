#!/usr/bin/env python3
"""Development wrapper for the installable ``clip.dfu`` command."""

from _bootstrap import SDK_ROOT  # noqa: F401
from clip.tools.dfu import main


if __name__ == "__main__":
    raise SystemExit(main())
