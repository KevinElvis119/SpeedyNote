#!/usr/bin/env python3
"""Minimal Microsoft Graph + identity mock for testing the OneDrive backend.

Implements just enough of the real API to exercise SpeedyNote's OneDrive sync
without an Azure subscription:

  OAuth (v2.0 endpoints under /<tenant>/oauth2/v2.0):
    POST devicecode   -> device_code / user_code / verification_uri / interval
    POST token        -> device_code grant (polls: pending once, then success),
                         refresh_token grant, authorization_code grant

  Graph (v1.0):
    GET    /me/drive/special/approot                       driveItem
    GET    /me/drive/special/approot/children              root children
    GET    /me/drive/special/approot:/<path>:/children      folder children
    GET    /me/drive/special/approot:/<path>:                driveItem
    GET    /me/drive/special/approot:/<path>:/content       file bytes
    PUT    /me/drive/special/approot:/<path>:/content       simple upload
    POST   /me/drive/special/approot:/<path>:/createUploadSession
    PUT    /upload/<id>                                     chunked upload
    POST   /me/drive/special/approot[:/<path>:]/children     create folder
    DELETE /me/drive/special/approot:/<path>:                delete (recursive)
    GET    /me/drive/special/approot/delta                  delta feed

Not a faithful implementation of Graph: it stores the tree in memory and only
supports the request shapes the client actually sends. That is the point -- it
pins the contract the backend has to honour.

    python3 tools/test-graph-server.py --port 8770

Then:

    SPEEDYNOTE_GRAPH_AUTHORITY=http://127.0.0.1:8770 \
    SPEEDYNOTE_GRAPH_BASE=http://127.0.0.1:8770/v1.0 \
      ./speedynote --test-sync-onedrive
"""

import argparse
import base64
import json
import os
import posixpath
import socket
import sys
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import parse_qs, quote, unquote, urlsplit

# --- in-memory app folder -------------------------------------------------
# path ('/' separated, '' = root) -> {"dir": bool, "content": bytes, "etag": str}
TREE = {"": {"dir": True, "content": b"", "etag": '"root,1"'}}
TREE_LOCK = threading.Lock()
VERSION = {"n": 1}          # bumped on every mutation, drives /delta
UPLOADS = {}                # upload id -> {"path": str, "buf": bytearray, "total": int}
UPLOADS_LOCK = threading.Lock()
COUNTER = {"n": 0}
OAUTH = {
    "device_polls": 0,       # pending answers served before approving
    "device_threshold": 1,   # 1 => second poll succeeds
    "access_serial": 0,
    "refresh_calls": 0,
    "devicecode_calls": 0,
    "code_exchanges": 0,
}


def etag_for(data: bytes, serial: int) -> str:
    import hashlib
    digest = hashlib.sha1(data).hexdigest()[:16]
    return '"%s,%d"' % (digest, serial)


def bump():
    VERSION["n"] += 1


def children_of(path: str):
    prefix = "" if path == "" else path + "/"
    out = []
    for key, item in TREE.items():
        if key == "" or key == path:
            continue
        if not key.startswith(prefix):
            continue
        rest = key[len(prefix):]
        if "/" in rest:
            continue          # only immediate children
        out.append((key, item))
    return sorted(out, key=lambda kv: kv[0])


def drive_item(path: str, item: dict) -> dict:
    name = path.split("/")[-1] if path else "approot"
    body = {
        "id": "id-" + (name or "root"),
        "name": name,
        "eTag": item["etag"],
        "lastModifiedDateTime": "2026-12-07T10:00:00Z",
    }
    if item["dir"]:
        body["folder"] = {"childCount": len(children_of(path))}
    else:
        body["file"] = {"mimeType": "application/octet-stream"}
        body["size"] = len(item["content"])
    return body


class Handler(BaseHTTPRequestHandler):
    server_version = "SpeedyNoteTestGraph/1.0"
    protocol_version = "HTTP/1.1"

    # --- helpers ---------------------------------------------------------
    def _read_body(self) -> bytes:
        try:
            length = int(self.headers.get("Content-Length", "0") or "0")
        except ValueError:
            length = 0
        if length <= 0:
            return b""
        return self.rfile.read(length)

    def _json(self, status: int, obj) -> None:
        data = json.dumps(obj).encode("utf-8")
        self.send_response(status)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def _error(self, status: int, code: str, message: str) -> None:
        self._json(status, {"error": {"code": code, "message": message}})

    def _oauth_error(self, error: str, description: str) -> None:
        self._json(400, {"error": error, "error_description": description})

    def _authorized(self) -> bool:
        header = self.headers.get("Authorization", "")
        if not header.startswith("Bearer "):
            self._error(401, "InvalidAuthenticationToken", "Access token is empty.")
            return False
        token = header[7:]
        if not token.startswith("AT-"):
            self._error(401, "InvalidAuthenticationToken", "Access token is invalid.")
            return False
        return True

    def _issue_tokens(self, with_refresh: bool = True) -> dict:
        OAUTH["access_serial"] += 1
        body = {
            "token_type": "Bearer",
            "access_token": "AT-%d" % OAUTH["access_serial"],
            "expires_in": 3600,
            "scope": "Files.ReadWrite.AppFolder offline_access",
        }
        if with_refresh:
            body["refresh_token"] = "RT-%d" % OAUTH["access_serial"]
        return body

    # --- path parsing ----------------------------------------------------
    def _parse_graph_path(self, raw_path: str):
        """Return (kind, path) for an approot URL.

        kind is one of: approot, children, item, content, session, delta, upload
        """
        path = unquote(urlsplit(raw_path).path)
        if "/v1.0/" not in path:
            return None, None
        rest = path.split("/v1.0/", 1)[1]
        if rest.startswith("upload/"):
            return "upload", rest[len("upload/"):]

        marker = "me/drive/special/approot"
        if not rest.startswith(marker):
            return None, None
        tail = rest[len(marker):]

        if tail in ("", "/"):
            return "approot", ""
        if tail.startswith(":/"):
            # :/path:/children | :/path:/content | :/path:/createUploadSession | :/path:
            inner = tail[2:]
            for suffix, kind in (("/children", "children"),
                                 ("/content", "content"),
                                 ("/createUploadSession", "session")):
                if inner.endswith(suffix):
                    path = inner[: -len(suffix)]
                    # The Graph syntax wraps the path as `:/<path>:` so the
                    # trailing colon is part of the wrapper, not the name.
                    if path.endswith(":"):
                        path = path[:-1]
                    return kind, path
            if inner.endswith(":"):
                return "item", inner[:-1]
            return "item", inner
        if tail.startswith("/children"):
            return "children", ""
        if tail.startswith("/delta"):
            return "delta", ""
        return None, None

    # --- Graph verbs -----------------------------------------------------
    def do_GET(self) -> None:
        self._read_body()
        kind, path = self._parse_graph_path(self.path)
        if kind is None:
            return self._error(400, "invalidRequest", "Unsupported URL %s" % self.path)

        if kind == "content":
            with TREE_LOCK:
                item = TREE.get(path)
                if not item or item["dir"]:
                    return self._error(404, "itemNotFound", "File not found.")
                data = item["content"]
                etag = item["etag"]
            self.send_response(200)
            self.send_header("Content-Type", "application/octet-stream")
            self.send_header("Content-Length", str(len(data)))
            self.send_header("ETag", etag)
            self.end_headers()
            self.wfile.write(data)
            return

        if not self._authorized():
            return

        if kind == "approot":
            self._json(200, {"id": "approot", "name": "approot",
                             "folder": {"childCount": len(children_of(""))},
                             "eTag": TREE[""]["etag"]})
            return

        if kind == "item":
            with TREE_LOCK:
                item = TREE.get(path)
                if not item:
                    return self._error(404, "itemNotFound", "Item not found.")
                body = drive_item(path, item)
            self._json(200, body)
            return

        if kind == "children":
            if path and not TREE.get(path, {}).get("dir"):
                return self._error(404, "itemNotFound", "Folder not found.")
            qs = parse_qs(urlsplit(self.path).query)
            top = int(qs.get("$top", ["200"])[0])
            start = int(qs.get("$skip", ["0"])[0]) if "$skip" in qs else 0
            with TREE_LOCK:
                kids = children_of(path)
                page = kids[start:start + top]
                values = [drive_item(p, it) for p, it in page]
            body = {"value": values}
            if start + top < len(kids):
                base = self.path.split("?")[0]
                body["@odata.nextLink"] = (
                    "http://%s%s?$top=%d&$skip=%d" % (self.headers.get("Host"),
                                                     base, top, start + top))
            self._json(200, body)
            return

        if kind == "delta":
            qs = parse_qs(urlsplit(self.path).query)
            token = qs.get("token", [""])[0] or qs.get("$deltatoken", [""])[0]
            with TREE_LOCK:
                version = VERSION["n"]
                values = [drive_item(p, it) for p, it in TREE.items() if p != ""]
            if token == "v%d" % version:
                values = []      # nothing changed since the caller's cursor
            base = "http://%s/v1.0/me/drive/special/approot/delta" % self.headers.get("Host")
            self._json(200, {"value": values,
                             "@odata.deltaLink": base + "?token=v%d" % version})
            return

        self._error(400, "invalidRequest", "Unsupported GET %s" % self.path)

    def do_POST(self) -> None:
        body = self._read_body()

        # --- OAuth ------------------------------------------------------
        if "/oauth2/v2.0/devicecode" in self.path:
            OAUTH["devicecode_calls"] += 1
            form = parse_qs(body.decode("utf-8"))
            scope = form.get("scope", [""])[0]
            self._json(200, {
                "device_code": "DEV-%d" % OAUTH["devicecode_calls"],
                "user_code": "ABCD-1234",
                "verification_uri": "https://microsoft.com/devicelogin",
                "expires_in": 900,
                "interval": 1,
                "message": "To sign in, use a web browser to open the page and enter the code.",
                "scope": scope,
            })
            return

        if "/oauth2/v2.0/token" in self.path:
            return self._token(body)

        # --- folder creation -------------------------------------------
        kind, path = self._parse_graph_path(self.path)
        if kind != "children":
            return self._error(400, "invalidRequest", "Unsupported POST %s" % self.path)
        if not self._authorized():
            return
        try:
            payload = json.loads(body or b"{}")
        except ValueError:
            return self._error(400, "invalidRequest", "Bad JSON")
        name = payload.get("name", "")
        if not name:
            return self._error(400, "invalidRequest", "name is required")
        new_path = name if not path else path + "/" + name
        with TREE_LOCK:
            existing = TREE.get(new_path)
            if existing is not None:
                behavior = payload.get("@microsoft.graph.conflictBehavior", "fail")
                if behavior == "fail":
                    return self._error(409, "nameAlreadyExists", "An item already exists.")
            if not TREE.get(path, {}).get("dir"):
                return self._error(404, "itemNotFound", "Parent folder not found.")
            COUNTER["n"] += 1
            TREE[new_path] = {"dir": True, "content": b"",
                              "etag": etag_for(new_path.encode(), COUNTER["n"])}
            bump()
            item = TREE[new_path]
            body = drive_item(new_path, item)
        self._json(201, body)

    def do_PUT(self) -> None:
        body = self._read_body()
        kind, path = self._parse_graph_path(self.path)

        if kind == "upload":
            return self._upload_chunk(path, body)

        if kind != "content":
            return self._error(400, "invalidRequest", "Unsupported PUT %s" % self.path)
        if not self._authorized():
            return
        parent = posixpath.dirname(path).lstrip("/")
        if parent and not TREE.get(parent, {}).get("dir"):
            return self._error(404, "itemNotFound", "Parent folder not found.")
        if len(body) == 0:
            return self._error(400, "invalidRequest", "Empty upload")
        with TREE_LOCK:
            COUNTER["n"] += 1
            TREE[path] = {"dir": False, "content": body,
                          "etag": etag_for(body, COUNTER["n"])}
            bump()
            item = TREE[path]
            body_out = drive_item(path, item)
        self._json(201, body_out)

    def do_DELETE(self) -> None:
        self._read_body()
        kind, path = self._parse_graph_path(self.path)
        if kind != "item":
            return self._error(400, "invalidRequest", "Unsupported DELETE %s" % self.path)
        if not self._authorized():
            return
        with TREE_LOCK:
            item = TREE.get(path)
            if not item:
                return self._error(404, "itemNotFound", "Item not found.")
            if item["dir"]:
                prefix = path + "/"
                for key in [k for k in TREE if k == path or k.startswith(prefix)]:
                    del TREE[key]
            else:
                del TREE[path]
            bump()
        self.send_response(204)
        self.send_header("Content-Length", "0")
        self.end_headers()

    # --- OAuth token endpoint -------------------------------------------
    def _token(self, body: bytes) -> None:
        form = parse_qs(body.decode("utf-8"))
        grant = form.get("grant_type", [""])[0]

        if grant == "urn:ietf:params:oauth:grant-type:device_code":
            OAUTH["device_polls"] += 1
            if OAUTH["device_polls"] <= OAUTH["device_threshold"]:
                # The client must survive at least one authorization_pending.
                return self._oauth_error("authorization_pending",
                                         "Authentication is still pending.")
            return self._json(200, self._issue_tokens())

        if grant == "refresh_token":
            OAUTH["refresh_calls"] += 1
            refresh = form.get("refresh_token", [""])[0]
            if not refresh.startswith("RT-"):
                return self._oauth_error("invalid_grant", "Invalid refresh token.")
            return self._json(200, self._issue_tokens())

        if grant == "authorization_code":
            OAUTH["code_exchanges"] += 1
            code = form.get("code", [""])[0]
            verifier = form.get("code_verifier", [""])[0]
            if not code:
                return self._oauth_error("invalid_request", "Missing code.")
            if not verifier:
                # PKCE is mandatory for this app registration.
                return self._oauth_error("invalid_request", "Missing code_verifier (PKCE).")
            return self._json(200, self._issue_tokens())

        return self._oauth_error("unsupported_grant_type", "Unknown grant_type")

    # --- chunked upload -------------------------------------------------
    def do_POST_upload_session(self) -> None:  # pragma: no cover - helper
        pass

    def _create_session(self) -> None:
        kind, path = self._parse_graph_path(self.path)
        if kind != "session":
            return self._error(400, "invalidRequest", "Not an upload session URL")
        if not self._authorized():
            return
        upload_id = "up-%d" % (len(UPLOADS) + 1)
        with UPLOADS_LOCK:
            UPLOADS[upload_id] = {"path": path, "buf": bytearray(), "total": -1}
        host = self.headers.get("Host")
        self._json(200, {
            "uploadUrl": "http://%s/v1.0/upload/%s" % (host, upload_id),
            "expirationDateTime": "2026-12-08T00:00:00Z",
        })

    def _upload_chunk(self, upload_id: str, body: bytes) -> None:
        # No Authorization check: Graph's uploadUrl is pre-authenticated, and the
        # documented client behaviour is to PUT to it without a bearer header.
        # Requiring one here would validate behaviour the real service rejects.
        with UPLOADS_LOCK:
            session = UPLOADS.get(upload_id)
            if session is None:
                return self._error(404, "itemNotFound", "Upload session not found.")
            range_header = self.headers.get("Content-Range", "")
            # bytes <start>-<end>/<total>
            try:
                start = int(range_header.split(" ")[1].split("-")[0])
                total = int(range_header.split("/")[1])
            except (IndexError, ValueError):
                return self._error(400, "invalidRequest", "Bad Content-Range")
            session["total"] = total
            if start != len(session["buf"]):
                return self._json(416, {
                    "nextExpectedRanges": ["%d-" % len(session["buf"])]})
            session["buf"].extend(body)
            complete = len(session["buf"]) >= total
            path = session["path"]
            data = bytes(session["buf"]) if complete else b""
            if not complete:
                return self._json(202, {"nextExpectedRanges": ["%d-" % len(session["buf"])]})
            del UPLOADS[upload_id]

        with TREE_LOCK:
            COUNTER["n"] += 1
            TREE[path] = {"dir": False, "content": data,
                          "etag": etag_for(data, COUNTER["n"])}
            bump()
            body_out = drive_item(path, TREE[path])
        self._json(201, body_out)

    def log_message(self, fmt: str, *args) -> None:
        sys.stderr.write("%s - %s\n" % (self.address_string(), fmt % args))


def main() -> int:
    parser = argparse.ArgumentParser(description="Mock Microsoft Graph + OAuth server")
    parser.add_argument("--port", type=int, default=8770)
    parser.add_argument("--tls-cert", default="")
    parser.add_argument("--tls-key", default="")
    args = parser.parse_args()

    # POST /...:/createUploadSession shares do_POST; route it here.
    original_post = Handler.do_POST

    def do_POST(self):  # noqa: N802
        kind, _ = self._parse_graph_path(self.path)
        if kind == "session":
            self._read_body()
            return self._create_session()
        return original_post(self)

    Handler.do_POST = do_POST

    server = ThreadingHTTPServer(("127.0.0.1", args.port), Handler)
    scheme = "http"
    if args.tls_cert and args.tls_key:
        import ssl
        context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        context.load_cert_chain(args.tls_cert, args.tls_key)
        server.socket = context.wrap_socket(server.socket, server_side=True)
        scheme = "https"
    sys.stderr.write("Mock Graph at %s://127.0.0.1:%d (authority base or /v1.0)\n"
                     % (scheme, args.port))
    sys.stderr.flush()
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        pass
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
