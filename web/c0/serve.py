#!/usr/bin/env python3
"""Static server for the web spike with the headers wasm pthreads needs.

COOP/COEP make the page cross-origin isolated so SharedArrayBuffer exists.
Usage: python serve.py <directory> [port] [romfs-dir]
If [romfs-dir] is given (or NXRT_ROMFS_DIR is set), /__romfs/<relative path> serves files from
that local dump folder with HTTP Range support, for the web runtime's on-demand RomFS reads.
"""
import functools
import http.server
import os
import pathlib
import sys
import urllib.parse


class Handler(http.server.SimpleHTTPRequestHandler):
    extensions_map = {
        **http.server.SimpleHTTPRequestHandler.extensions_map,
        ".wasm": "application/wasm",
        ".js": "text/javascript",
        ".mjs": "text/javascript",
    }
    romfs_dir = None

    def end_headers(self):
        self.send_header("Cross-Origin-Opener-Policy", "same-origin")
        self.send_header("Cross-Origin-Embedder-Policy", "require-corp")
        self.send_header("Cross-Origin-Resource-Policy", "same-origin")
        self.send_header("Cache-Control", "no-store")
        super().end_headers()

    def log_message(self, fmt, *args):
        sys.stderr.write("%s - %s\n" % (self.address_string(), fmt % args))

    def _is_romfs(self):
        return urllib.parse.urlsplit(self.path).path.startswith("/__romfs/")

    def _serve_romfs(self, head_only):
        root = self.romfs_dir
        if root is None:
            self.send_error(404, "no romfs dir configured")
            return
        raw = urllib.parse.urlsplit(self.path).path
        rel = urllib.parse.unquote(raw[len("/__romfs/"):])
        parts = [p for p in rel.split("/") if p not in ("", ".")]
        if any(p == ".." for p in parts) or any("\\" in p or "\x00" in p for p in parts):
            self.send_error(403, "bad romfs path")
            return
        target = root.joinpath(*parts)
        try:
            if not target.is_file():
                self.send_error(404, "romfs file not found")
                return
            size = target.stat().st_size
        except OSError:
            self.send_error(404, "romfs file not accessible")
            return
        start, end = 0, size - 1
        status = 200
        rng = self.headers.get("Range")
        if rng:
            if not rng.startswith("bytes=") or "," in rng:
                self.send_response(416)
                self.send_header("Content-Range", f"bytes */{size}")
                self.send_header("Content-Length", "0")
                self.end_headers()
                return
            spec = rng[6:].strip()
            a, _, b = spec.partition("-")
            try:
                if a == "":
                    # suffix range: last N bytes
                    n = int(b)
                    if n <= 0:
                        raise ValueError
                    start = max(0, size - n)
                    end = size - 1
                else:
                    start = int(a)
                    end = int(b) if b else size - 1
                    if start < 0 or start >= size:
                        raise ValueError
                    end = min(end, size - 1)
                    if end < start:
                        raise ValueError
                status = 206
            except ValueError:
                self.send_response(416)
                self.send_header("Content-Range", f"bytes */{size}")
                self.send_header("Content-Length", "0")
                self.end_headers()
                return
        length = (end - start + 1) if size > 0 else 0
        self.send_response(status)
        self.send_header("Content-Type", "application/octet-stream")
        self.send_header("Accept-Ranges", "bytes")
        if status == 206:
            self.send_header("Content-Range", f"bytes {start}-{end}/{size}")
        self.send_header("Content-Length", str(length))
        self.end_headers()
        if head_only or length == 0:
            return
        try:
            with open(target, "rb") as f:
                f.seek(start)
                remaining = length
                while remaining > 0:
                    chunk = f.read(min(262144, remaining))
                    if not chunk:
                        break
                    self.wfile.write(chunk)
                    remaining -= len(chunk)
        except (BrokenPipeError, ConnectionResetError):
            pass

    def do_GET(self):
        if self._is_romfs():
            return self._serve_romfs(False)
        return super().do_GET()

    def do_HEAD(self):
        if self._is_romfs():
            return self._serve_romfs(True)
        return super().do_HEAD()


def main():
    directory = pathlib.Path(sys.argv[1] if len(sys.argv) > 1 else ".").resolve()
    port = int(sys.argv[2]) if len(sys.argv) > 2 else 8765
    romfs_arg = sys.argv[3] if len(sys.argv) > 3 else os.environ.get("NXRT_ROMFS_DIR", "")
    Handler.romfs_dir = pathlib.Path(romfs_arg).resolve() if romfs_arg else None
    handler = functools.partial(Handler, directory=str(directory))
    server = http.server.ThreadingHTTPServer(("127.0.0.1", port), handler)
    extra = f", /__romfs/ -> {Handler.romfs_dir}" if Handler.romfs_dir else ""
    print(f"serving {directory} at http://127.0.0.1:{port}/ (COOP/COEP on{extra})", flush=True)
    server.serve_forever()


if __name__ == "__main__":
    main()
