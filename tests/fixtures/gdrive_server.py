#!/usr/bin/env python3
"""Local mock Google OAuth2 + Google Drive API v3 server for put.gd integration tests (#2346)."""
import base64
import hashlib
import http.server
import json
import re
import socketserver
import sys
import threading
import urllib.parse
import uuid


class ThreadingServer(socketserver.ThreadingMixIn, http.server.HTTPServer):
    daemon_threads = True
    allow_reuse_address = True


class State:
    def __init__(self, port: int):
        self.port = port
        self.lock = threading.Lock()
        self.client_id = "test-client-id.apps.googleusercontent.com"
        self.client_secret = "test-client-secret-value"
        self.accept_any_nonempty_client = False
        self.last_token_client_id = ""
        self.last_token_had_secret = False
        self.account = {
            "permissionId": "acct-perm-001",
            "displayName": "Alex Synthetic",
            "emailAddress": "alex@example.test",
        }
        self.auth_codes = {}  # code -> {redirect_uri, code_challenge, scope}
        self.refresh_tokens = {}  # refresh_token -> {account_id, active}
        self.access_tokens = {}  # access_token -> {refresh_token, valid}
        self.revoked_tokens = []
        self.rotate_refresh_next = False
        self.fail_next_auth_once = False
        self.fail_resumable_chunk_once = False
        self.omit_range_once = False
        self.fail_next_multipart_503_after_save = False
        self.fail_next_probe_503 = False
        self.fail_next_probe_401 = False
        self.fail_next_refresh = False
        self.fail_next_file_delete_401 = False
        self.fail_next_perm_list_503 = False
        self.fail_next_perm_delete_404_keep = False
        self.force_list_page_size = 0
        self.hold_next_refresh = False
        self.refresh_waiting = False
        self.refresh_release = threading.Event()
        self.last_rotated_refresh_token = ""
        self.files_list_count = 0
        self.root_get_calls = 0
        self.refresh_count = 0
        self.upload_count = 0
        self.permission_create_count = 0
        self.files = {}  # file_id -> {id, name, mimeType, parents, data, md5, version, trashed, appProperties, permissions}
        self.uploads = {}  # upload_id -> {meta, total, chunks: bytearray, aborted: bool}
        self.aborted_uploads = []

    def base_url(self) -> str:
        return f"http://127.0.0.1:{self.port}"

    def make_file_resource(self, f: dict) -> dict:
        res = {
            "id": f["id"],
            "name": f["name"],
            "mimeType": f["mimeType"],
            "parents": list(f["parents"]),
            "trashed": bool(f["trashed"]),
            "version": str(f["version"]),
            "appProperties": dict(f["appProperties"]),
            "webViewLink": f"{self.base_url()}/file/d/{f['id']}/view?usp=sharing",
        }
        if f["mimeType"] != "application/vnd.google-apps.folder":
            res["size"] = str(len(f["data"]))
            res["md5Checksum"] = f["md5"]
            res["headRevisionId"] = f.get("head_rev", "rev-1")
        return res


def parse_drive_query(q: str, files: list) -> list:
    """Minimal Drive v3 query evaluator supporting our exact queries."""
    results = []
    for f in files:
        # trashed = false
        if "trashed = false" in q and f["trashed"]:
            continue
        # mimeType = '...'
        m_eq = re.search(r"mimeType\s*=\s*'([^']*)'", q)
        if m_eq and f["mimeType"] != m_eq.group(1):
            continue
        # mimeType != '...'
        m_ne = re.search(r"mimeType\s*!=\s*'([^']*)'", q)
        if m_ne and f["mimeType"] == m_ne.group(1):
            continue
        # '<parent>' in parents
        m_par = re.search(r"'((?:\\.|[^'\\])*)'\s+in\s+parents", q)
        if m_par:
            parent = m_par.group(1).replace("\\'", "'").replace("\\\\", "\\")
            if parent not in f["parents"]:
                continue
        # name = '<escaped>'
        m_name = re.search(r"name\s*=\s*'((?:\\.|[^'\\])*)'", q)
        if m_name:
            name = m_name.group(1).replace("\\'", "'").replace("\\\\", "\\")
            if f["name"] != name:
                continue
        # appProperties has { key='...' and value='...' }
        m_prop = re.search(
            r"appProperties\s+has\s*\{\s*key='((?:\\.|[^'\\])*)'\s+and\s+value='((?:\\.|[^'\\])*)'\s*\}",
            q,
        )
        if m_prop:
            pk = m_prop.group(1).replace("\\'", "'").replace("\\\\", "\\")
            pv = m_prop.group(2).replace("\\'", "'").replace("\\\\", "\\")
            if f["appProperties"].get(pk) != pv:
                continue
        results.append(f)
    return results


def parse_multipart_related(content_type: str, body: bytes):
    m = re.search(r"boundary=([^\s;]+)", content_type)
    if not m:
        return None, None
    boundary = ("--" + m.group(1).strip('"')).encode("ascii")
    parts = body.split(boundary)
    if len(parts) < 4:
        return None, None
    p1 = parts[1].split(b"\r\n\r\n", 1)
    p2 = parts[2].split(b"\r\n\r\n", 1)
    if len(p1) != 2 or len(p2) != 2:
        return None, None
    meta = json.loads(p1[1].rstrip(b"\r\n").decode("utf-8"))
    data = p2[1]
    if data.endswith(b"\r\n"):
        data = data[:-2]
    return meta, data


def make_handler(state: State):
    class Handler(http.server.BaseHTTPRequestHandler):
        protocol_version = "HTTP/1.1"

        def log_message(self, format, *args):
            pass

        def send_json(self, code: int, obj: dict, extra_headers=None):
            raw = json.dumps(obj).encode("utf-8")
            self.send_response(code)
            self.send_header("Content-Type", "application/json; charset=utf-8")
            self.send_header("Content-Length", str(len(raw)))
            for k, v in (extra_headers or []):
                self.send_header(k, v)
            self.end_headers()
            self.wfile.write(raw)

        def send_empty(self, code: int, extra_headers=None):
            self.send_response(code)
            self.send_header("Content-Length", "0")
            for k, v in (extra_headers or []):
                self.send_header(k, v)
            self.end_headers()

        def read_body(self) -> bytes:
            length = int(self.headers.get("Content-Length", "0"))
            return self.rfile.read(length) if length > 0 else b""

        def check_auth(self) -> bool:
            auth = self.headers.get("Authorization", "")
            if not auth.startswith("Bearer "):
                self.send_json(401, {"error": {"code": 401, "message": "Missing token"}})
                return False
            token = auth[7:].strip()
            with state.lock:
                if state.fail_next_auth_once:
                    state.fail_next_auth_once = False
                    self.send_json(401, {"error": {"code": 401, "message": "Expired token"}})
                    return False
                info = state.access_tokens.get(token)
                if not info or not info["valid"]:
                    self.send_json(401, {"error": {"code": 401, "message": "Invalid token"}})
                    return False
                rt = state.refresh_tokens.get(info["refresh_token"])
                if not rt or not rt["active"]:
                    self.send_json(401, {"error": {"code": 401, "message": "Revoked token"}})
                    return False
            return True

        def do_GET(self):
            parsed = urllib.parse.urlparse(self.path)
            path = parsed.path
            qs = urllib.parse.parse_qs(parsed.query)

            # Admin inspection endpoint for tests.
            if path == "/__admin/state":
                with state.lock:
                    self.send_json(
                        200,
                        {
                            "revokedTokens": list(state.revoked_tokens),
                            "abortedUploads": list(state.aborted_uploads),
                            "rootGetCalls": state.root_get_calls,
                            "refreshCount": state.refresh_count,
                            "refreshWaiting": state.refresh_waiting,
                            "lastRotatedRefreshToken": state.last_rotated_refresh_token,
                            "filesListCount": state.files_list_count,
                            "uploadCount": state.upload_count,
                            "permissionCreateCount": state.permission_create_count,
                            "lastTokenClientId": state.last_token_client_id,
                            "lastTokenHadSecret": state.last_token_had_secret,
                            "fileIds": list(state.files.keys()),
                        },
                    )
                return

            # Simulated Google OAuth2 authorization screen: issues a code for tests.
            if path == "/o/oauth2/v2/auth":
                cid = qs.get("client_id", [""])[0]
                redirect_uri = qs.get("redirect_uri", [""])[0]
                state_param = qs.get("state", [""])[0]
                challenge = qs.get("code_challenge", [""])[0]
                scope = qs.get("scope", [""])[0]
                if cid != state.client_id:
                    self.send_json(400, {"error": "invalid_client"})
                    return
                code = "auth-code-" + uuid.uuid4().hex
                with state.lock:
                    state.auth_codes[code] = {
                        "redirect_uri": redirect_uri,
                        "code_challenge": challenge,
                        "scope": scope,
                    }
                cb = f"{redirect_uri}?code={urllib.parse.quote(code)}&state={urllib.parse.quote(state_param)}"
                self.send_json(200, {"callbackUrl": cb, "code": code, "state": state_param})
                return

            # Public anonymous viewer link check (used by testDestination).
            m_view = re.match(r"^/file/d/([^/]+)/view$", path)
            if m_view:
                fid = urllib.parse.unquote(m_view.group(1))
                with state.lock:
                    f = state.files.get(fid)
                    is_public = bool(
                        f
                        and not f["trashed"]
                        and any(p["type"] == "anyone" and p["role"] == "reader" for p in f["permissions"].values())
                    )
                if is_public:
                    body = b"<html><body>Drive Preview</body></html>"
                    self.send_response(200)
                    self.send_header("Content-Type", "text/html")
                    self.send_header("Content-Length", str(len(body)))
                    self.end_headers()
                    self.wfile.write(body)
                else:
                    self.send_json(403, {"error": "forbidden"})
                return

            if not self.check_auth():
                return

            if path == "/drive/v3/about":
                with state.lock:
                    self.send_json(200, {"user": dict(state.account)})
                return

            if path == "/drive/v3/files":
                q = qs.get("q", [""])[0]
                pt = int(qs.get("pageToken", ["0"])[0] or "0")
                with state.lock:
                    state.files_list_count += 1
                    matched = parse_drive_query(q, list(state.files.values()))
                    matched.sort(key=lambda item: item["name"])
                    page_sz = state.force_list_page_size if state.force_list_page_size > 0 else len(matched) + 1
                    chunk = matched[pt:pt + page_sz]
                    next_pt = str(pt + page_sz) if (pt + page_sz) < len(matched) else ""
                    out = [state.make_file_resource(item) for item in chunk]
                resp = {"files": out}
                if next_pt:
                    resp["nextPageToken"] = next_pt
                self.send_json(200, resp)
                return

            m_perms = re.match(r"^/drive/v3/files/([^/]+)/permissions$", path)
            if m_perms:
                fid = urllib.parse.unquote(m_perms.group(1))
                with state.lock:
                    if state.fail_next_perm_list_503:
                        state.fail_next_perm_list_503 = False
                        self.send_json(503, {"error": {"code": 503, "message": "Temporary permissions error"}})
                        return
                    f = state.files.get(fid)
                    if not f:
                        self.send_json(404, {"error": {"code": 404, "message": "Not found"}})
                        return
                    perms = list(f["permissions"].values())
                self.send_json(200, {"permissions": perms})
                return

            m_file = re.match(r"^/drive/v3/files/([^/]+)$", path)
            if m_file:
                fid = urllib.parse.unquote(m_file.group(1))
                with state.lock:
                    if fid == "root":
                        state.root_get_calls += 1
                        # Real Drive v3 returns 404 for GET /drive/v3/files/root under drive.file scope!
                        self.send_json(404, {"error": {"code": 404, "message": "File not found: root"}})
                        return
                    f = state.files.get(fid)
                    if not f:
                        self.send_json(404, {"error": {"code": 404, "message": "Not found"}})
                        return
                    self.send_json(200, state.make_file_resource(f))
                return

            self.send_json(404, {"error": "unknown_route"})

        def do_POST(self):
            parsed = urllib.parse.urlparse(self.path)
            path = parsed.path
            qs = urllib.parse.parse_qs(parsed.query)
            raw = self.read_body()

            if path == "/__admin/releaseRefresh":
                with state.lock:
                    state.refresh_release.set()
                self.send_json(200, {"ok": True})
                return

            # Admin mutations for tests.
            if path == "/__admin/config":
                cfg = json.loads(raw.decode("utf-8"))
                with state.lock:
                    if "account" in cfg:
                        state.account.update(cfg["account"])
                    if "clientSecret" in cfg:
                        state.client_secret = str(cfg["clientSecret"])
                    if "acceptAnyNonEmptyClient" in cfg:
                        state.accept_any_nonempty_client = bool(cfg["acceptAnyNonEmptyClient"])
                    if "holdNextRefresh" in cfg:
                        state.hold_next_refresh = bool(cfg["holdNextRefresh"])
                        if state.hold_next_refresh:
                            state.refresh_release.clear()
                            state.refresh_waiting = False
                    if "rotateRefreshNext" in cfg:
                        state.rotate_refresh_next = bool(cfg["rotateRefreshNext"])
                    if "failNextAuthOnce" in cfg:
                        state.fail_next_auth_once = bool(cfg["failNextAuthOnce"])
                    if "failResumableChunkOnce" in cfg:
                        state.fail_resumable_chunk_once = bool(cfg["failResumableChunkOnce"])
                    if "omitRangeOnce" in cfg:
                        state.omit_range_once = bool(cfg["omitRangeOnce"])
                    if "failNextMultipart503AfterSave" in cfg:
                        state.fail_next_multipart_503_after_save = bool(cfg["failNextMultipart503AfterSave"])
                    if "failNextProbe503" in cfg:
                        state.fail_next_probe_503 = bool(cfg["failNextProbe503"])
                    if "failNextProbe401" in cfg:
                        state.fail_next_probe_401 = bool(cfg["failNextProbe401"])
                    if "failNextRefresh" in cfg:
                        state.fail_next_refresh = bool(cfg["failNextRefresh"])
                    if "failNextFileDelete401" in cfg:
                        state.fail_next_file_delete_401 = bool(cfg["failNextFileDelete401"])
                    if "failNextPermList503" in cfg:
                        state.fail_next_perm_list_503 = bool(cfg["failNextPermList503"])
                    if "failNextPermDelete404Keep" in cfg:
                        state.fail_next_perm_delete_404_keep = bool(cfg["failNextPermDelete404Keep"])
                    if "forceListPageSize" in cfg:
                        state.force_list_page_size = int(cfg["forceListPageSize"])
                    if "addPermission" in cfg:
                        ap = cfg["addPermission"]
                        fid = ap["fileId"]
                        if fid in state.files:
                            pid = ap.get("id") or ("perm-" + uuid.uuid4().hex[:10])
                            state.files[fid]["permissions"][pid] = {
                                "id": pid,
                                "type": ap.get("type", "anyone"),
                                "role": ap.get("role", "reader"),
                            }
                    if "renameFile" in cfg:
                        fid = cfg["renameFile"]["id"]
                        if fid in state.files:
                            state.files[fid]["name"] = cfg["renameFile"]["name"]
                    if "mutateFile" in cfg:
                        fid = cfg["mutateFile"]["id"]
                        if fid in state.files:
                            state.files[fid]["version"] += 1
                            state.files[fid]["head_rev"] = "rev-" + uuid.uuid4().hex[:8]
                            state.files[fid]["data"] = b"externally modified"
                            state.files[fid]["md5"] = hashlib.md5(state.files[fid]["data"]).hexdigest()
                    if "trashFile" in cfg:
                        fid = cfg["trashFile"]
                        if fid in state.files:
                            state.files[fid]["trashed"] = True
                    if "seedSession" in cfg:
                        rt = cfg["seedSession"]["refreshToken"]
                        at = cfg["seedSession"]["accessToken"]
                        state.refresh_tokens[rt] = {"account_id": state.account["permissionId"], "active": True}
                        state.access_tokens[at] = {"refresh_token": rt, "valid": True}
                self.send_json(200, {"ok": True})
                return

            if path == "/token":
                form = urllib.parse.parse_qs(raw.decode("utf-8"))
                grant = form.get("grant_type", [""])[0]
                cid = form.get("client_id", [""])[0]
                csec = form.get("client_secret", [""])[0]
                with state.lock:
                    state.last_token_client_id = cid
                    state.last_token_had_secret = bool(csec.strip())
                    client_ok = (
                        bool(cid.strip()) and bool(csec.strip())
                        if state.accept_any_nonempty_client
                        else (cid == state.client_id and csec == state.client_secret)
                    )
                if not client_ok:
                    self.send_json(401, {"error": "invalid_client"})
                    return
                if grant == "authorization_code":
                    code = form.get("code", [""])[0]
                    verifier = form.get("code_verifier", [""])[0]
                    redirect_uri = form.get("redirect_uri", [""])[0]
                    with state.lock:
                        info = state.auth_codes.pop(code, None)
                    if not info or info["redirect_uri"] != redirect_uri:
                        self.send_json(400, {"error": "invalid_grant"})
                        return
                    expected_challenge = (
                        base64.urlsafe_b64encode(hashlib.sha256(verifier.encode("ascii")).digest())
                        .rstrip(b"=")
                        .decode("ascii")
                    )
                    if expected_challenge != info["code_challenge"]:
                        self.send_json(400, {"error": "invalid_grant", "error_description": "pkce_mismatch"})
                        return
                    rt = "1//refresh-" + uuid.uuid4().hex
                    at = "ya29.access-" + uuid.uuid4().hex
                    with state.lock:
                        state.refresh_tokens[rt] = {"account_id": state.account["permissionId"], "active": True}
                        state.access_tokens[at] = {"refresh_token": rt, "valid": True}
                    self.send_json(
                        200,
                        {
                            "access_token": at,
                            "refresh_token": rt,
                            "expires_in": 3600,
                            "scope": info["scope"],
                            "token_type": "Bearer",
                        },
                    )
                    return

                if grant == "refresh_token":
                    rt = form.get("refresh_token", [""])[0]
                    should_hold = False
                    with state.lock:
                        if state.hold_next_refresh:
                            state.hold_next_refresh = False
                            state.refresh_waiting = True
                            should_hold = True
                    if should_hold:
                        state.refresh_release.wait(timeout=15.0)
                        with state.lock:
                            state.refresh_waiting = False
                    with state.lock:
                        if state.fail_next_refresh:
                            state.fail_next_refresh = False
                            self.send_json(400, {"error": "invalid_grant"})
                            return
                        info = state.refresh_tokens.get(rt)
                        if not info or not info["active"]:
                            self.send_json(400, {"error": "invalid_grant"})
                            return
                        state.refresh_count += 1
                        new_rt = None
                        if state.rotate_refresh_next:
                            state.rotate_refresh_next = False
                            new_rt = "1//refresh-rot-" + uuid.uuid4().hex
                            state.last_rotated_refresh_token = new_rt
                            state.refresh_tokens[new_rt] = {"account_id": info["account_id"], "active": True}
                            info["active"] = False
                        effective_rt = new_rt or rt
                        at = "ya29.refreshed-" + uuid.uuid4().hex
                        state.access_tokens[at] = {"refresh_token": effective_rt, "valid": True}
                    resp = {
                        "access_token": at,
                        "expires_in": 3600,
                        "scope": "https://www.googleapis.com/auth/drive.file",
                        "token_type": "Bearer",
                    }
                    if new_rt:
                        resp["refresh_token"] = new_rt
                    self.send_json(200, resp)
                    return

                self.send_json(400, {"error": "unsupported_grant_type"})
                return

            if path == "/revoke":
                form = urllib.parse.parse_qs(raw.decode("utf-8"))
                tok = form.get("token", [""])[0]
                with state.lock:
                    state.revoked_tokens.append(tok)
                    if tok in state.refresh_tokens:
                        state.refresh_tokens[tok]["active"] = False
                        self.send_empty(200)
                        return
                    if tok in state.access_tokens:
                        state.access_tokens[tok]["valid"] = False
                        self.send_empty(200)
                        return
                self.send_json(400, {"error": "invalid_token"})
                return

            if not self.check_auth():
                return

            # Create folder or metadata-only file
            if path == "/drive/v3/files":
                meta = json.loads(raw.decode("utf-8"))
                fid = "fld-" + uuid.uuid4().hex[:12] if meta.get("mimeType") == "application/vnd.google-apps.folder" else "fil-" + uuid.uuid4().hex[:12]
                entry = {
                    "id": fid,
                    "name": meta.get("name", "untitled"),
                    "mimeType": meta.get("mimeType", "application/octet-stream"),
                    "parents": list(meta.get("parents") or ["root"]),
                    "data": b"",
                    "md5": hashlib.md5(b"").hexdigest(),
                    "version": 1,
                    "trashed": False,
                    "appProperties": dict(meta.get("appProperties") or {}),
                    "permissions": {},
                }
                with state.lock:
                    state.files[fid] = entry
                    out = state.make_file_resource(entry)
                self.send_json(200, out)
                return

            # Create permission
            m_perms = re.match(r"^/drive/v3/files/([^/]+)/permissions$", path)
            if m_perms:
                fid = urllib.parse.unquote(m_perms.group(1))
                body = json.loads(raw.decode("utf-8"))
                with state.lock:
                    f = state.files.get(fid)
                    if not f or f["trashed"]:
                        self.send_json(404, {"error": {"code": 404, "message": "Not found"}})
                        return
                    pid = "perm-" + uuid.uuid4().hex[:10]
                    perm = {"id": pid, "type": body.get("type", ""), "role": body.get("role", "")}
                    f["permissions"][pid] = perm
                    # Real Google Drive API v3 increments file.version on permission mutations.
                    f["version"] += 1
                    state.permission_create_count += 1
                self.send_json(200, perm)
                return

            # Upload multipart or resumable initiate
            if path == "/upload/drive/v3/files":
                upload_type = qs.get("uploadType", [""])[0]
                if upload_type == "multipart":
                    meta, data = parse_multipart_related(self.headers.get("Content-Type", ""), raw)
                    if meta is None:
                        self.send_json(400, {"error": {"code": 400, "message": "Invalid multipart"}})
                        return
                    fid = "fil-" + uuid.uuid4().hex[:12]
                    entry = {
                        "id": fid,
                        "name": meta.get("name", "untitled"),
                        "mimeType": meta.get("mimeType", "application/octet-stream"),
                        "parents": list(meta.get("parents") or ["root"]),
                        "data": data,
                        "md5": hashlib.md5(data).hexdigest(),
                        "version": 1,
                        "trashed": False,
                        "appProperties": dict(meta.get("appProperties") or {}),
                        "permissions": {},
                    }
                    with state.lock:
                        state.upload_count += 1
                        state.files[fid] = entry
                        out = state.make_file_resource(entry)
                        fail_after = state.fail_next_multipart_503_after_save
                        state.fail_next_multipart_503_after_save = False
                    if fail_after:
                        self.send_json(503, {"error": {"code": 503, "message": "Backend Error after commit"}})
                        return
                    self.send_json(200, out)
                    return

                if upload_type == "resumable":
                    meta = json.loads(raw.decode("utf-8"))
                    total = int(self.headers.get("X-Upload-Content-Length", "0"))
                    uid = "res-" + uuid.uuid4().hex
                    with state.lock:
                        state.uploads[uid] = {
                            "meta": meta,
                            "total": total,
                            "data": bytearray(),
                            "aborted": False,
                        }
                    loc = f"{state.base_url()}/upload/drive/v3/files?uploadType=resumable&upload_id={uid}"
                    self.send_empty(200, [("Location", loc)])
                    return

            self.send_json(404, {"error": "unknown_post"})

        def do_PUT(self):
            parsed = urllib.parse.urlparse(self.path)
            qs = urllib.parse.parse_qs(parsed.query)
            if parsed.path != "/upload/drive/v3/files":
                self.send_json(404, {"error": "unknown_put"})
                return
            if not self.check_auth():
                return
            uid = qs.get("upload_id", [""])[0]
            raw = self.read_body()
            cr = self.headers.get("Content-Range", "")

            with state.lock:
                # Status probe: bytes */total
                if cr.startswith("bytes */") and state.fail_next_probe_401:
                    state.fail_next_probe_401 = False
                    self.send_json(401, {"error": {"code": 401, "message": "Expired token during probe"}})
                    return
                if cr.startswith("bytes */") and state.fail_next_probe_503:
                    state.fail_next_probe_503 = False
                    self.send_json(503, {"error": {"code": 503, "message": "Transient probe error"}})
                    return
                session = state.uploads.get(uid)
                if not session or session["aborted"]:
                    self.send_json(404, {"error": {"code": 404, "message": "Upload not found"}})
                    return

                # Status probe: bytes */total
                if cr.startswith("bytes */"):
                    committed = len(session["data"])
                    if committed == 0:
                        self.send_empty(308)
                    else:
                        self.send_empty(308, [("Range", f"bytes=0-{committed - 1}")])
                    return

                if state.fail_resumable_chunk_once and len(session["data"]) > 0:
                    state.fail_resumable_chunk_once = False
                    self.send_json(503, {"error": {"code": 503, "message": "Transient chunk error"}})
                    return

                m = re.match(r"^bytes (\d+)-(\d+)/(\d+)$", cr)
                if not m:
                    self.send_json(400, {"error": {"code": 400, "message": "Bad Content-Range"}})
                    return
                start, end, total = int(m.group(1)), int(m.group(2)), int(m.group(3))
                if start != len(session["data"]) or (end - start + 1) != len(raw) or total != session["total"]:
                    self.send_json(400, {"error": {"code": 400, "message": "Range mismatch"}})
                    return

                if state.omit_range_once and len(session["data"]) == 0:
                    state.omit_range_once = False
                    # Simulate 308 without Range (0 bytes committed) so client retries cleanly.
                    self.send_empty(308)
                    return

                session["data"].extend(raw)
                committed = len(session["data"])
                if committed < total:
                    self.send_empty(308, [("Range", f"bytes=0-{committed - 1}")])
                    return

                data = bytes(session["data"])
                meta = session["meta"]
                fid = "fil-" + uuid.uuid4().hex[:12]
                entry = {
                    "id": fid,
                    "name": meta.get("name", "untitled"),
                    "mimeType": meta.get("mimeType", "application/octet-stream"),
                    "parents": list(meta.get("parents") or ["root"]),
                    "data": data,
                    "md5": hashlib.md5(data).hexdigest(),
                    "version": 1,
                    "trashed": False,
                    "appProperties": dict(meta.get("appProperties") or {}),
                    "permissions": {},
                }
                state.files[fid] = entry
                del state.uploads[uid]
                out = state.make_file_resource(entry)
            self.send_json(200, out)

        def do_DELETE(self):
            parsed = urllib.parse.urlparse(self.path)
            path = parsed.path
            qs = urllib.parse.parse_qs(parsed.query)
            if not self.check_auth():
                return

            if path == "/upload/drive/v3/files":
                uid = qs.get("upload_id", [""])[0]
                with state.lock:
                    if uid in state.uploads:
                        state.uploads[uid]["aborted"] = True
                        state.aborted_uploads.append(uid)
                        self.send_empty(499)
                        return
                self.send_empty(404)
                return

            m_perm = re.match(r"^/drive/v3/files/([^/]+)/permissions/([^/]+)$", path)
            if m_perm:
                fid = urllib.parse.unquote(m_perm.group(1))
                pid = urllib.parse.unquote(m_perm.group(2))
                with state.lock:
                    if state.fail_next_perm_delete_404_keep:
                        state.fail_next_perm_delete_404_keep = False
                        self.send_empty(404)
                        return
                    f = state.files.get(fid)
                    if not f or pid not in f["permissions"]:
                        self.send_empty(404)
                        return
                    del f["permissions"][pid]
                    # Real Google Drive API v3 increments file.version on permission mutations.
                    f["version"] += 1
                self.send_empty(204)
                return

            m_file = re.match(r"^/drive/v3/files/([^/]+)$", path)
            if m_file:
                fid = urllib.parse.unquote(m_file.group(1))
                with state.lock:
                    if state.fail_next_file_delete_401:
                        state.fail_next_file_delete_401 = False
                        self.send_json(401, {"error": {"code": 401, "message": "Expired token during delete"}})
                        return
                    if fid not in state.files:
                        self.send_empty(404)
                        return
                    del state.files[fid]
                self.send_empty(204)
                return

            self.send_json(404, {"error": "unknown_delete"})

    return Handler


def main():
    server = ThreadingServer(("127.0.0.1", 0), None)
    port = server.server_address[1]
    state = State(port)
    server.RequestHandlerClass = make_handler(state)
    print(json.dumps({"port": port, "url": state.base_url()}), flush=True)
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        pass


if __name__ == "__main__":
    main()
