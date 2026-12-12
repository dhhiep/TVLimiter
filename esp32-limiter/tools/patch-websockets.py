"""PlatformIO pre-build step: raise the WebSockets library's frame limit.

WebSockets.h unconditionally redefines WEBSOCKETS_MAX_DATA_SIZE to 15 KB, so a -D flag cannot override it,
and the TV's installed-app list (~23 KB) would make the library drop the connection. Patch the header in place;
the edit is idempotent and is re-applied if the library is re-downloaded."""
Import("env")  # noqa: F821  (provided by PlatformIO)
from pathlib import Path

hdr = Path(env.subst("$PROJECT_LIBDEPS_DIR")) / env.subst("$PIOENV") / "WebSockets" / "src" / "WebSockets.h"  # noqa: F821
if hdr.exists():
    text = hdr.read_text()
    patched = text.replace("#define WEBSOCKETS_MAX_DATA_SIZE (15 * 1024)", "#define WEBSOCKETS_MAX_DATA_SIZE (64 * 1024)")
    if patched != text:
        hdr.write_text(patched)
        print("patch-websockets: frame limit raised to 64 KB")
