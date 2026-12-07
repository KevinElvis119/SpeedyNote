#!/usr/bin/env python3
"""Minimal WebDAV server for testing SpeedyNote's sync backend.

Not a production server: it implements exactly the subset the sync engine uses
(PROPFIND depth 0/1, GET, PUT, DELETE, MKCOL) with ETags taken from file size +
mtime, which is enough to exercise the compare/transfer/conflict logic over a
real HTTP connection.

    python3 tools/test-webdav-server.py --root /tmp/dav --port 8765
    ./speedynote --test-sync-webdav        # reads SPEEDYNOTE_TEST_WEBDAV_*

Options:
    --root   directory that backs the DAV tree (created if missing)
    --port   TCP port to listen on (default 8765)
    --user   require HTTP Basic auth with this username
    --pass   ... and this password
"""

import argparse
import base64
import email.utils
import hashlib
import os
import posixpath
import sys
import threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import quote, unquote, urlsplit

PROPFIND_BODY = """<?xml version="1.0" encoding="utf-8"?>
<d:multistatus xmlns:d="DAV:">
"""


def etag_for(path: str) -> str:
    """Content hash: the engine's conflict detection is strongest when the
    server's ETag actually changes with content."""
    digest = hashlib.sha1()
    with open(path, "rb") as handle:
        for chunk in iter(lambda: handle.read(1 << 20), b""):
            digest.update(chunk)
    return digest.hexdigest()


class DavHandler(BaseHTTPRequestHandler):
    server_version = "SpeedyNoteTestDAV/1.0"
    protocol_version = "HTTP/1.1"

    # --- plumbing ---------------------------------------------------------
    def _root(self) -> str:
        return self.server.root  # type: ignore[attr-defined]

    def _fs_path(self) -> str:
        path = unquote(urlsplit(self.path).path)
        clean = posixpath.normpath(path)
        if clean in ("/", "."):
            return self._root()
        parts = [p for p in clean.split("/") if p not in ("", ".", "..")]
        return os.path.join(self._root(), *parts)

    def _href(self, fs_path: str, is_dir: bool) -> str:
        rel = os.path.relpath(fs_path, self._root())
        if rel == ".":
            href = "/"
        else:
            href = "/" + "/".join(quote(part) for part in rel.split(os.sep))
        if is_dir and not href.endswith("/"):
            href += "/"
        return href

    def _check_auth(self) -> bool:
        user = self.server.user  # type: ignore[attr-defined]
        password = self.server.password  # type: ignore[attr-defined]
        if not user:
            return True
        header = self.headers.get("Authorization", "")
        if not header.startswith("Basic "):
            self._unauthorized()
            return False
        try:
            decoded = base64.b64decode(header[6:]).decode("utf-8")
        except Exception:
            self._unauthorized()
            return False
        supplied_user, _, supplied_pass = decoded.partition(":")
        if supplied_user != user or supplied_pass != password:
            self._unauthorized()
            return False
        return True

    def _unauthorized(self) -> None:
        self.send_response(401)
        self.send_header("WWW-Authenticate", 'Basic realm="testdav"')
        self.send_header("Content-Length", "0")
        self.end_headers()

    def _drain_body(self) -> None:
        """Consume the request body.

        Required: PROPFIND and DELETE carry bodies we do not need, and leaving
        them in the socket makes the next request on the same (keep-alive)
        connection parse as garbage -- which shows up as a confusing HTTP 400
        several requests later.
        """
        try:
            length = int(self.headers.get("Content-Length", "0") or "0")
        except ValueError:
            length = 0
        remaining = length
        while remaining > 0:
            chunk = self.rfile.read(min(remaining, 1 << 20))
            if not chunk:
                break
            remaining -= len(chunk)

    def _send(self, status: int, body: bytes = b"", content_type: str = "text/plain") -> None:
        self.send_response(status)
        if body:
            self.send_header("Content-Type", content_type)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        if body:
            self.wfile.write(body)

    # --- verbs ------------------------------------------------------------
    def do_PROPFIND(self) -> None:
        self._drain_body()
        if not self._check_auth():
            return
        fs_path = self._fs_path()
        if not os.path.exists(fs_path):
            self._send(404)
            return

        depth = self.headers.get("Depth", "1")
        entries = [fs_path]
        if depth != "0" and os.path.isdir(fs_path):
            for name in sorted(os.listdir(fs_path)):
                entries.append(os.path.join(fs_path, name))

        chunks = [PROPFIND_BODY]
        for entry in entries:
            is_dir = os.path.isdir(entry)
            stat = os.stat(entry)
            props = [
                "<d:getlastmodified>%s</d:getlastmodified>"
                % email.utils.formatdate(stat.st_mtime, usegmt=True),
            ]
            if is_dir:
                props.append("<d:resourcetype><d:collection/></d:resourcetype>")
            else:
                props.append("<d:resourcetype/>")
                props.append("<d:getcontentlength>%d</d:getcontentlength>" % stat.st_size)
                props.append("<d:getetag>\"%s\"</d:getetag>" % etag_for(entry))
            chunks.append(
                "<d:response><d:href>%s</d:href><d:propstat><d:prop>%s</d:prop>"
                "<d:status>HTTP/1.1 200 OK</d:status></d:propstat></d:response>"
                % (self._href(entry, is_dir), "".join(props)))
        chunks.append("</d:multistatus>")
        body = "".join(chunks).encode("utf-8")
        self._send(207, body, "application/xml; charset=utf-8")

    def do_GET(self) -> None:
        if not self._check_auth():
            return
        fs_path = self._fs_path()
        if os.path.isdir(fs_path):
            self._send(405)
            return
        if not os.path.exists(fs_path):
            self._send(404)
            return
        with open(fs_path, "rb") as handle:
            data = handle.read()
        self.send_response(200)
        self.send_header("Content-Type", "application/octet-stream")
        self.send_header("Content-Length", str(len(data)))
        self.send_header("ETag", '"%s"' % etag_for(fs_path))
        self.end_headers()
        self.wfile.write(data)

    def do_PUT(self) -> None:
        if not self._check_auth():
            return
        fs_path = self._fs_path()
        parent = os.path.dirname(fs_path)
        if not os.path.isdir(parent):
            self._send(409)
            return
        length = int(self.headers.get("Content-Length", "0"))
        remaining = length
        created = not os.path.exists(fs_path)
        with open(fs_path, "wb") as handle:
            while remaining > 0:
                chunk = self.rfile.read(min(remaining, 1 << 20))
                if not chunk:
                    break
                handle.write(chunk)
                remaining -= len(chunk)
        self.send_response(201 if created else 204)
        self.send_header("ETag", '"%s"' % etag_for(fs_path))
        self.send_header("Content-Length", "0")
        self.end_headers()

    def do_MKCOL(self) -> None:
        self._drain_body()
        if not self._check_auth():
            return
        fs_path = self._fs_path()
        if os.path.exists(fs_path):
            self._send(405)
            return
        if not os.path.isdir(os.path.dirname(fs_path)):
            self._send(409)
            return
        os.mkdir(fs_path)
        self._send(201)

    def do_DELETE(self) -> None:
        self._drain_body()
        if not self._check_auth():
            return
        fs_path = self._fs_path()
        if not os.path.exists(fs_path):
            self._send(404)
            return
        if os.path.isdir(fs_path):
            import shutil
            shutil.rmtree(fs_path)
        else:
            os.remove(fs_path)
        self._send(204)

    def log_message(self, fmt: str, *args) -> None:
        sys.stderr.write("%s - %s\n" % (self.address_string(), fmt % args))


def main() -> int:
    parser = argparse.ArgumentParser(description="Minimal WebDAV server for sync tests")
    parser.add_argument("--root", default="/tmp/speedynote-testdav")
    parser.add_argument("--port", type=int, default=8765)
    parser.add_argument("--user", default="")
    parser.add_argument("--pass", dest="password", default="")
    parser.add_argument("--tls-cert", default="",
                        help="PEM certificate; enables HTTPS when combined with --tls-key")
    parser.add_argument("--tls-key", default="")
    args = parser.parse_args()

    os.makedirs(args.root, exist_ok=True)
    server = ThreadingHTTPServer(("127.0.0.1", args.port), DavHandler)
    scheme = "http"
    if args.tls_cert and args.tls_key:
        # Self-signed HTTPS, for exercising the client's TLS path (the app's
        # "accept self-signed certificates" option makes this usable).
        import ssl
        context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        context.load_cert_chain(args.tls_cert, args.tls_key)
        server.socket = context.wrap_socket(server.socket, server_side=True)
        scheme = "https"
    server.root = args.root          # type: ignore[attr-defined]
    server.user = args.user          # type: ignore[attr-defined]
    server.password = args.password  # type: ignore[attr-defined]
    sys.stderr.write("Serving %s at %s://127.0.0.1:%d/\n"
                     % (args.root, scheme, args.port))
    sys.stderr.flush()
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        pass
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
