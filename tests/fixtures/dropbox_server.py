#!/usr/bin/env python3
"""Local mock Dropbox OAuth2 PKCE + API v2 server for put.gd integration tests (#2359)."""
import base64
import hashlib
import http.server
import json
import secrets
import socketserver
import sys
import threading
import time
import urllib.parse

BLOCK_SIZE = 4 * 1024 * 1024


def compute_content_hash(data: bytes) -> str:
    overall = hashlib.sha256()
    for i in range(0, len(data), BLOCK_SIZE):
        overall.update(hashlib.sha256(data[i:i + BLOCK_SIZE]).digest())
    return overall.hexdigest()


class State:
    def __init__(self, port: int):
        self.lock = threading.Lock()
        self.port = port
        self.base_url = f"http://127.0.0.1:{port}"
        self.app_keys = {"test-dropbox-app-key", "test-dropbox-app-key-2"}
        self.account = {
            "account_id": "dbid:AAH4f99T0taONIb-OurWxbNQ6ywGRopQngc",
            "display_name": "Alex Synthetic",
            "email": "alex@example.test",
        }
        self.required_scope = (
            "account_info.read files.metadata.read files.content.write sharing.read sharing.write"
        )
        # Active codes, refresh tokens, access tokens
        self.auth_codes = {}  # code -> {client_id, redirect_uri, challenge, scope}
        self.refresh_tokens = {}  # rt -> {client_id, revoked, account_id, access_tokens: set}
        self.access_tokens = {}  # at -> {client_id, refresh_token, expires_at, revoked, expired_forced, account_id}
        # Filesystem inside App folder (/Apps/put.gd)
        self.folders = {}  # path_lower -> {id, name, path_display, path_lower}
        self.files = {}  # path_lower -> {id, name, path_display, path_lower, rev, size, content_hash, data}
        self.files_by_id = {}  # file_id -> path_lower
        self.upload_sessions = {}  # session_id -> bytearray
        self.shared_links = {}  # url -> {file_id, path_lower, visibility, rlkey}
        self.list_cursors = {}  # cursor -> list of remaining entries
        self.seq = 0
        # Fault injection & telemetry
        self.rotate_refresh = False
        self.delay_refresh_ms = 0
        self.refresh_barrier_enabled = False
        self.refresh_barrier = threading.Event()
        self.refresh_barrier.set()
        self.revoke_fail = False
        self.incorrect_offset_once = False
        self.simulate_parent_rev_race = False
        self.share_team_only = False
        self.force_missing_scope = False
        self.force_missing_refresh = False
        self.fail_get_current_account_once = False
        self.share_create_500_once = False
        self.share_revoke_fail_once = False
        self.move_and_replace_after_metadata = None
        self.created_replacements = []
        self.omit_share_link_fields_once = []
        self.omit_list_link_fields_once = []
        self.force_share_already_exists_once = False
        self.mutate_file_rev_after_share_create = None
        self.malform_next_list_links = None
        self.omit_token_account_id_once = False
        self.token_account_id_override_once = None
        self.list_page_size = 200
        self.counts = {
            "token_exchange": 0,
            "token_refresh_started": 0,
            "token_refresh": 0,
            "token_revoke": 0,
            "get_metadata": 0,
            "upload": 0,
            "session_start": 0,
            "session_append": 0,
            "session_finish": 0,
            "delete_v2": 0,
            "share_create": 0,
            "share_revoke": 0,
        }

    def next_id(self, prefix: str) -> str:
        self.seq += 1
        return f"{prefix}:{self.seq:08x}"

    def issue_tokens(self, client_id: str, refresh_token: str | None = None,
                     account_id: str | None = None, expires_in: int = 14400):
        acct = account_id or self.account["account_id"]
        if refresh_token is None:
            refresh_token = "rt-" + secrets.token_hex(12)
            self.refresh_tokens[refresh_token] = {
                "client_id": client_id,
                "revoked": False,
                "account_id": acct,
                "access_tokens": set(),
            }
        at = "sl." + secrets.token_hex(16)
        self.access_tokens[at] = {
            "client_id": client_id,
            "refresh_token": refresh_token,
            "expires_at": time.time() + expires_in,
            "revoked": False,
            "expired_forced": False,
            "account_id": acct,
        }
        self.refresh_tokens[refresh_token]["access_tokens"].add(at)
        return at, refresh_token, expires_in


class Handler(http.server.BaseHTTPRequestHandler):
    server_version = "MockDropbox/1.0"

    def log_message(self, fmt, *args):
        pass

    def _send_json(self, status: int, obj: dict):
        raw = json.dumps(obj).encode("utf-8")
        self.send_response(status)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(raw)))
        self.end_headers()
        self.wfile.write(raw)

    def _send_text(self, status: int, text: str, content_type: str = "text/plain; charset=utf-8"):
        raw = text.encode("utf-8")
        self.send_response(status)
        self.send_header("Content-Type", content_type)
        self.send_header("Content-Length", str(len(raw)))
        self.end_headers()
        self.wfile.write(raw)

    def _read_body(self) -> bytes:
        length = int(self.headers.get("Content-Length", "0") or "0")
        return self.rfile.read(length) if length > 0 else b""

    def _read_json(self) -> dict:
        raw = self._read_body()
        if not raw.strip():
            return {}
        return json.loads(raw.decode("utf-8"))

    def _auth_token(self) -> tuple[str | None, dict | None]:
        auth = self.headers.get("Authorization", "")
        if not auth.startswith("Bearer "):
            return None, None
        tok = auth[7:].strip()
        st: State = self.server.state
        info = st.access_tokens.get(tok)
        if not info:
            return tok, None
        return tok, info

    def _require_auth(self):
        tok, info = self._auth_token()
        if not info or info["revoked"]:
            self._send_json(401, {"error_summary": "invalid_access_token/.", "error": {".tag": "invalid_access_token"}})
            return None, None
        if info["expired_forced"] or info["expires_at"] <= time.time():
            self._send_json(401, {"error_summary": "expired_access_token/.", "error": {".tag": "expired_access_token"}})
            return None, None
        return tok, info

    def _resolve_file(self, locator: str):
        st: State = self.server.state
        if locator.startswith("id:"):
            pl = st.files_by_id.get(locator)
            return st.files.get(pl) if pl else None
        return st.files.get(locator.lower())

    def do_GET(self):
        st: State = self.server.state
        parsed = urllib.parse.urlparse(self.path)
        if parsed.path == "/__health":
            self._send_text(200, "ok")
            return
        if parsed.path == "/__state":
            with st.lock:
                self._send_json(200, {
                    "counts": dict(st.counts),
                    "folders": list(st.folders.keys()),
                    "files": {k: {fk: fv for fk, fv in v.items() if fk != "data"} for k, v in st.files.items()},
                    "shared_links": list(st.shared_links.keys()),
                    "created_replacements": list(st.created_replacements),
                    "revoked_refresh_count": sum(1 for v in st.refresh_tokens.values() if v["revoked"]),
                })
            return
        if parsed.path.startswith("/scl/fi/"):
            qs = urllib.parse.parse_qs(parsed.query)
            rlkey = qs.get("rlkey", [""])[0]
            with st.lock:
                for url, meta in st.shared_links.items():
                    if parsed.path in url and meta["rlkey"] == rlkey and meta["visibility"] == "public":
                        self._send_text(200, "<html><body>Dropbox Preview</body></html>", "text/html")
                        return
            self.send_response(302)
            self.send_header("Location", "/login")
            self.send_header("Content-Length", "0")
            self.end_headers()
            return
        if parsed.path == "/login":
            self._send_text(200, "<html><body>Login required</body></html>", "text/html")
            return
        self._send_text(404, "not found")

    def do_POST(self):
        st: State = self.server.state
        parsed = urllib.parse.urlparse(self.path)
        path = parsed.path

        if path == "/__control":
            body = self._read_json()
            with st.lock:
                if "register_code" in body:
                    rc = body["register_code"]
                    code = rc.get("code") or ("code-" + secrets.token_hex(8))
                    st.auth_codes[code] = {
                        "client_id": rc["client_id"],
                        "redirect_uri": rc["redirect_uri"],
                        "challenge": rc["code_challenge"],
                        "scope": rc.get("scope", st.required_scope),
                    }
                    self._send_json(200, {"code": code})
                    return
                if "seed_session" in body:
                    ss = body["seed_session"]
                    at, rt, exp = st.issue_tokens(ss.get("client_id", "test-dropbox-app-key"),
                                                  account_id=ss.get("account_id"))
                    if ss.get("expired"):
                        st.access_tokens[at]["expired_forced"] = True
                    self._send_json(200, {"access_token": at, "refresh_token": rt, "expires_in": exp})
                    return
                if "expire_all_access" in body:
                    for info in st.access_tokens.values():
                        info["expired_forced"] = True
                if "revoke_all_refresh" in body:
                    for info in st.refresh_tokens.values():
                        info["revoked"] = True
                    for info in st.access_tokens.values():
                        info["revoked"] = True
                if "rotate_refresh" in body:
                    st.rotate_refresh = bool(body["rotate_refresh"])
                if "delay_refresh_ms" in body:
                    st.delay_refresh_ms = int(body["delay_refresh_ms"])
                if body.get("hold_refresh_barrier"):
                    st.refresh_barrier_enabled = True
                    st.refresh_barrier.clear()
                if body.get("release_refresh_barrier"):
                    st.refresh_barrier_enabled = False
                    st.refresh_barrier.set()
                if "revoke_fail" in body:
                    st.revoke_fail = bool(body["revoke_fail"])
                if "incorrect_offset_once" in body:
                    st.incorrect_offset_once = bool(body["incorrect_offset_once"])
                if "simulate_parent_rev_race" in body:
                    st.simulate_parent_rev_race = bool(body["simulate_parent_rev_race"])
                if "share_team_only" in body:
                    st.share_team_only = bool(body["share_team_only"])
                if "force_missing_scope" in body:
                    st.force_missing_scope = bool(body["force_missing_scope"])
                if "force_missing_refresh" in body:
                    st.force_missing_refresh = bool(body["force_missing_refresh"])
                if "fail_get_current_account_once" in body:
                    st.fail_get_current_account_once = bool(body["fail_get_current_account_once"])
                if "share_create_500_once" in body:
                    st.share_create_500_once = bool(body["share_create_500_once"])
                if "share_revoke_fail_once" in body:
                    st.share_revoke_fail_once = bool(body["share_revoke_fail_once"])
                if "move_and_replace_after_metadata" in body:
                    st.move_and_replace_after_metadata = body["move_and_replace_after_metadata"]
                if "omit_share_link_fields_once" in body:
                    st.omit_share_link_fields_once = list(body["omit_share_link_fields_once"])
                if "omit_list_link_fields_once" in body:
                    st.omit_list_link_fields_once = list(body["omit_list_link_fields_once"])
                if "force_share_already_exists_once" in body:
                    st.force_share_already_exists_once = bool(body["force_share_already_exists_once"])
                if "reset_replacements" in body:
                    st.created_replacements = []
                if "mutate_file_rev_after_share_create" in body:
                    st.mutate_file_rev_after_share_create = body["mutate_file_rev_after_share_create"]
                if "malform_next_list_links" in body:
                    st.malform_next_list_links = body["malform_next_list_links"]
                if "omit_token_account_id_once" in body:
                    st.omit_token_account_id_once = bool(body["omit_token_account_id_once"])
                if "token_account_id_override_once" in body:
                    st.token_account_id_override_once = body["token_account_id_override_once"]
                if "seed_upload_session" in body:
                    spec = body["seed_upload_session"]
                    sid = "sess-" + secrets.token_hex(8)
                    st.upload_sessions[sid] = bytearray(b"x" * int(spec.get("data_len", 0)))
                    self._send_json(200, {"session_id": sid})
                    return
                if "add_app_key" in body:
                    st.app_keys.add(body["add_app_key"])
                if "move_and_replace_file" in body:
                    spec = body["move_and_replace_file"]
                    old_pl = spec["from"].lower()
                    new_fp = spec["to"]
                    new_pl = new_fp.lower()
                    if old_pl in st.files:
                        orig = st.files.pop(old_pl)
                        orig["path_display"] = new_fp
                        orig["path_lower"] = new_pl
                        orig["name"] = new_fp.rsplit("/", 1)[-1]
                        st.files[new_pl] = orig
                        st.files_by_id[orig["id"]] = new_pl
                        # Place an unrelated replacement file at the old path.
                        repl_data = spec.get("replacement", "unrelated-file").encode("utf-8")
                        repl_id = st.next_id("id")
                        repl_rev = st.next_id("rev").replace(":", "")
                        repl_meta = {
                            ".tag": "file",
                            "id": repl_id,
                            "name": spec["from"].rsplit("/", 1)[-1],
                            "path_display": spec["from"],
                            "path_lower": old_pl,
                            "rev": repl_rev,
                            "size": len(repl_data),
                            "content_hash": compute_content_hash(repl_data),
                            "data": repl_data,
                        }
                        st.files[old_pl] = repl_meta
                        st.files_by_id[repl_id] = old_pl
                        st.created_replacements.append({k: v for k, v in repl_meta.items() if k != "data"})
                if "list_page_size" in body:
                    st.list_page_size = int(body["list_page_size"])
                if "set_account" in body:
                    st.account.update(body["set_account"])
                if "add_folder" in body:
                    fp = body["add_folder"]
                    name = fp.rsplit("/", 1)[-1]
                    st.folders[fp.lower()] = {
                        ".tag": "folder",
                        "id": st.next_id("id"),
                        "name": name,
                        "path_display": fp,
                        "path_lower": fp.lower(),
                    }
                if "mutate_file_rev" in body:
                    target = body["mutate_file_rev"].lower()
                    if target in st.files:
                        st.files[target]["rev"] = st.next_id("rev").replace(":", "")
                        st.files[target]["data"] = b"modified-externally"
                        st.files[target]["size"] = len(st.files[target]["data"])
                        st.files[target]["content_hash"] = compute_content_hash(st.files[target]["data"])
                if "reset_counts" in body:
                    for k in st.counts:
                        st.counts[k] = 0
            self._send_json(200, {"ok": True})
            return

        if path == "/oauth2/token":
            raw = self._read_body().decode("utf-8")
            form = {k: v[0] for k, v in urllib.parse.parse_qs(raw, keep_blank_values=True).items()}
            # Public PKCE client MUST NEVER send client_secret.
            if "client_secret" in form:
                self._send_json(400, {"error": "invalid_request", "error_description": "public PKCE client must not send client_secret"})
                return
            grant = form.get("grant_type", "")
            client_id = form.get("client_id", "")
            with st.lock:
                valid_client = client_id in st.app_keys
            if not valid_client:
                self._send_json(400, {"error": "invalid_client"})
                return
            if grant == "authorization_code":
                code = form.get("code", "")
                verifier = form.get("code_verifier", "")
                redirect_uri = form.get("redirect_uri", "")
                with st.lock:
                    st.counts["token_exchange"] += 1
                    rec = st.auth_codes.pop(code, None)
                    if not rec:
                        self._send_json(400, {"error": "invalid_grant"})
                        return
                    expected_challenge = base64.urlsafe_b64encode(
                        hashlib.sha256(verifier.encode("ascii")).digest()
                    ).rstrip(b"=").decode("ascii")
                    if (rec["client_id"] != client_id or rec["redirect_uri"] != redirect_uri
                            or rec["challenge"] != expected_challenge):
                        self._send_json(400, {"error": "invalid_grant"})
                        return
                    at, rt, exp = st.issue_tokens(client_id)
                    resp = {
                        "access_token": at,
                        "token_type": "bearer",
                        "expires_in": exp,
                        "scope": "account_info.read" if st.force_missing_scope else rec["scope"],
                    }
                    if st.omit_token_account_id_once:
                        st.omit_token_account_id_once = False
                    elif st.token_account_id_override_once is not None:
                        resp["account_id"] = st.token_account_id_override_once
                        st.token_account_id_override_once = None
                    else:
                        resp["account_id"] = st.account["account_id"]
                    if not st.force_missing_refresh:
                        resp["refresh_token"] = rt
                    self._send_json(200, resp)
                return
            if grant == "refresh_token":
                rt = form.get("refresh_token", "")
                with st.lock:
                    st.counts["token_refresh_started"] += 1
                    delay = st.delay_refresh_ms
                    hold_barrier = st.refresh_barrier_enabled
                if hold_barrier:
                    if not st.refresh_barrier.wait(timeout=30.0):
                        self._send_json(500, {"error": "barrier_timeout", "error_description": "refresh barrier timed out"})
                        return
                if delay > 0:
                    time.sleep(delay / 1000.0)
                with st.lock:
                    st.counts["token_refresh"] += 1
                    rec = st.refresh_tokens.get(rt)
                    if not rec or rec["revoked"] or rec["client_id"] != client_id:
                        self._send_json(400, {"error": "invalid_grant"})
                        return
                    if st.rotate_refresh:
                        rec["revoked"] = True
                        at, new_rt, exp = st.issue_tokens(client_id, account_id=rec["account_id"])
                        self._send_json(200, {
                            "access_token": at,
                            "refresh_token": new_rt,
                            "token_type": "bearer",
                            "expires_in": exp,
                            "scope": st.required_scope,
                        })
                    else:
                        at, _, exp = st.issue_tokens(client_id, refresh_token=rt, account_id=rec["account_id"])
                        self._send_json(200, {
                            "access_token": at,
                            "token_type": "bearer",
                            "expires_in": exp,
                            "scope": st.required_scope,
                        })
                return
            self._send_json(400, {"error": "unsupported_grant_type"})
            return

        if path == "/2/auth/token/revoke":
            with st.lock:
                tok, info = self._require_auth()
                if not info:
                    return
                st.counts["token_revoke"] += 1
                if st.revoke_fail:
                    self._send_json(500, {"error_summary": "internal_error"})
                    return
                rt = info["refresh_token"]
                if rt in st.refresh_tokens:
                    st.refresh_tokens[rt]["revoked"] = True
                    for linked_at in st.refresh_tokens[rt]["access_tokens"]:
                        if linked_at in st.access_tokens:
                            st.access_tokens[linked_at]["revoked"] = True
                info["revoked"] = True
            self._send_text(200, "null", "application/json")
            return

        if path == "/2/users/get_current_account":
            with st.lock:
                _, info = self._require_auth()
                if not info:
                    return
                if st.fail_get_current_account_once:
                    st.fail_get_current_account_once = False
                    self._send_json(500, {"error_summary": "internal_error"})
                    return
                self._send_json(200, {
                    "account_id": st.account["account_id"],
                    "name": {"display_name": st.account["display_name"]},
                    "email": st.account["email"],
                })
            return

        if path == "/2/files/list_folder":
            body = self._read_json()
            with st.lock:
                _, info = self._require_auth()
                if not info:
                    return
                entries = list(st.folders.values())
                page = entries[:st.list_page_size]
                rem = entries[st.list_page_size:]
                if rem:
                    cursor = "cur-" + secrets.token_hex(8)
                    st.list_cursors[cursor] = rem
                    self._send_json(200, {"entries": page, "cursor": cursor, "has_more": True})
                else:
                    self._send_json(200, {"entries": page, "cursor": "done", "has_more": False})
            return

        if path == "/2/files/list_folder/continue":
            body = self._read_json()
            with st.lock:
                _, info = self._require_auth()
                if not info:
                    return
                rem = st.list_cursors.pop(body.get("cursor", ""), [])
                page = rem[:st.list_page_size]
                rest = rem[st.list_page_size:]
                if rest:
                    cursor = "cur-" + secrets.token_hex(8)
                    st.list_cursors[cursor] = rest
                    self._send_json(200, {"entries": page, "cursor": cursor, "has_more": True})
                else:
                    self._send_json(200, {"entries": page, "cursor": "done", "has_more": False})
            return

        if path == "/2/files/create_folder_v2":
            body = self._read_json()
            fp = body.get("path", "")
            with st.lock:
                _, info = self._require_auth()
                if not info:
                    return
                pl = fp.lower()
                if pl in st.folders or pl in st.files:
                    self._send_json(409, {
                        "error_summary": "path/conflict/folder/.",
                        "error": {".tag": "path", "path": {".tag": "conflict", "conflict": {".tag": "folder"}}},
                    })
                    return
                meta = {
                    ".tag": "folder",
                    "id": st.next_id("id"),
                    "name": fp.rsplit("/", 1)[-1],
                    "path_display": fp,
                    "path_lower": pl,
                }
                st.folders[pl] = meta
                self._send_json(200, {"metadata": meta})
            return

        if path == "/2/files/get_metadata":
            body = self._read_json()
            locator = body.get("path", "")
            with st.lock:
                _, info = self._require_auth()
                if not info:
                    return
                st.counts["get_metadata"] += 1
                if locator.lower() in st.folders:
                    self._send_json(200, st.folders[locator.lower()])
                    return
                f = self._resolve_file(locator)
                if not f:
                    self._send_json(409, {
                        "error_summary": "path/not_found/.",
                        "error": {".tag": "path", "path": {".tag": "not_found"}},
                    })
                    return
                meta = {k: v for k, v in f.items() if k != "data"}
                if st.move_and_replace_after_metadata:
                    spec = st.move_and_replace_after_metadata
                    target_from = spec["from"].lower()
                    if f["path_lower"] == target_from or f["id"] == spec.get("id"):
                        st.move_and_replace_after_metadata = None
                        old_pl = f["path_lower"]
                        new_fp = spec["to"]
                        new_pl = new_fp.lower()
                        orig = st.files.pop(old_pl)
                        orig["path_display"] = new_fp
                        orig["path_lower"] = new_pl
                        orig["name"] = new_fp.rsplit("/", 1)[-1]
                        st.files[new_pl] = orig
                        st.files_by_id[orig["id"]] = new_pl
                        repl_data = spec.get("replacement", "unrelated-replacement").encode("utf-8")
                        repl_id = st.next_id("id")
                        repl_rev = st.next_id("rev").replace(":", "")
                        repl_meta = {
                            ".tag": "file",
                            "id": repl_id,
                            "name": spec["from"].rsplit("/", 1)[-1],
                            "path_display": spec["from"],
                            "path_lower": old_pl,
                            "rev": repl_rev,
                            "size": len(repl_data),
                            "content_hash": compute_content_hash(repl_data),
                            "data": repl_data,
                        }
                        st.files[old_pl] = repl_meta
                        st.files_by_id[repl_id] = old_pl
                        st.created_replacements.append({k: v for k, v in repl_meta.items() if k != "data"})
                self._send_json(200, meta)
            return

        if path == "/2/files/upload":
            arg_hdr = self.headers.get("Dropbox-API-Arg", "")
            # Dropbox strictly requires US-ASCII in Dropbox-API-Arg!
            try:
                arg_hdr.encode("ascii")
            except UnicodeEncodeError:
                self._send_text(400, "Dropbox-API-Arg must be US-ASCII")
                return
            arg = json.loads(arg_hdr)
            data = self._read_body()
            with st.lock:
                _, info = self._require_auth()
                if not info:
                    return
                st.counts["upload"] += 1
                fp = arg["path"]
                pl = fp.lower()
                if pl in st.files or pl in st.folders:
                    self._send_json(409, {
                        "error_summary": "path/conflict/file/.",
                        "error": {".tag": "path", "path": {".tag": "conflict", "conflict": {".tag": "file"}}},
                    })
                    return
                fid = st.next_id("id")
                rev = st.next_id("rev").replace(":", "")
                meta = {
                    ".tag": "file",
                    "id": fid,
                    "name": fp.rsplit("/", 1)[-1],
                    "path_display": fp,
                    "path_lower": pl,
                    "rev": rev,
                    "size": len(data),
                    "content_hash": compute_content_hash(data),
                    "data": data,
                }
                st.files[pl] = meta
                st.files_by_id[fid] = pl
                self._send_json(200, {k: v for k, v in meta.items() if k != "data"})
            return

        if path == "/2/files/upload_session/start":
            data = self._read_body()
            with st.lock:
                _, info = self._require_auth()
                if not info:
                    return
                st.counts["session_start"] += 1
                sid = "sess-" + secrets.token_hex(8)
                st.upload_sessions[sid] = bytearray(data)
                self._send_json(200, {"session_id": sid})
            return

        if path == "/2/files/upload_session/append_v2":
            arg = json.loads(self.headers.get("Dropbox-API-Arg", "{}"))
            data = self._read_body()
            with st.lock:
                _, info = self._require_auth()
                if not info:
                    return
                st.counts["session_append"] += 1
                sid = arg.get("cursor", {}).get("session_id", "")
                offset = int(arg.get("cursor", {}).get("offset", -1))
                buf = st.upload_sessions.get(sid)
                if buf is None:
                    self._send_json(409, {"error_summary": "not_found/.", "error": {".tag": "not_found"}})
                    return
                if st.incorrect_offset_once and len(data) > 0:
                    st.incorrect_offset_once = False
                    # Simulate server already having received half or current offset mismatch
                    self._send_json(409, {
                        "error_summary": "incorrect_offset/.",
                        "error": {".tag": "incorrect_offset", "correct_offset": len(buf)},
                    })
                    return
                if offset != len(buf):
                    self._send_json(409, {
                        "error_summary": "incorrect_offset/.",
                        "error": {".tag": "incorrect_offset", "correct_offset": len(buf)},
                    })
                    return
                buf.extend(data)
                self._send_text(200, "null", "application/json")
            return

        if path == "/2/files/upload_session/finish":
            arg_hdr = self.headers.get("Dropbox-API-Arg", "")
            try:
                arg_hdr.encode("ascii")
            except UnicodeEncodeError:
                self._send_text(400, "Dropbox-API-Arg must be US-ASCII")
                return
            arg = json.loads(arg_hdr)
            data = self._read_body()
            with st.lock:
                _, info = self._require_auth()
                if not info:
                    return
                st.counts["session_finish"] += 1
                sid = arg.get("cursor", {}).get("session_id", "")
                offset = int(arg.get("cursor", {}).get("offset", -1))
                buf = st.upload_sessions.get(sid)
                if buf is None:
                    self._send_json(409, {
                        "error_summary": "lookup_failed/not_found/.",
                        "error": {".tag": "lookup_failed", "lookup_failed": {".tag": "not_found"}},
                    })
                    return
                if offset != len(buf):
                    self._send_json(409, {
                        "error_summary": "lookup_failed/incorrect_offset/.",
                        "error": {".tag": "lookup_failed",
                                  "lookup_failed": {".tag": "incorrect_offset", "correct_offset": len(buf)}},
                    })
                    return
                buf.extend(data)
                fp = arg["commit"]["path"]
                pl = fp.lower()
                if pl in st.files or pl in st.folders:
                    self._send_json(409, {
                        "error_summary": "path/conflict/file/.",
                        "error": {".tag": "path", "path": {".tag": "conflict", "conflict": {".tag": "file"}}},
                    })
                    return
                raw = bytes(st.upload_sessions.pop(sid))
                fid = st.next_id("id")
                rev = st.next_id("rev").replace(":", "")
                meta = {
                    ".tag": "file",
                    "id": fid,
                    "name": fp.rsplit("/", 1)[-1],
                    "path_display": fp,
                    "path_lower": pl,
                    "rev": rev,
                    "size": len(raw),
                    "content_hash": compute_content_hash(raw),
                    "data": raw,
                }
                st.files[pl] = meta
                st.files_by_id[fid] = pl
                self._send_json(200, {k: v for k, v in meta.items() if k != "data"})
            return

        if path == "/2/files/delete_v2":
            body = self._read_json()
            locator = body.get("path", "")
            parent_rev = body.get("parent_rev")
            with st.lock:
                _, info = self._require_auth()
                if not info:
                    return
                st.counts["delete_v2"] += 1
                f = self._resolve_file(locator)
                if not f:
                    self._send_json(409, {
                        "error_summary": "path_lookup/not_found/.",
                        "error": {".tag": "path_lookup", "path_lookup": {".tag": "not_found"}},
                    })
                    return
                if st.simulate_parent_rev_race:
                    st.simulate_parent_rev_race = False
                    f["rev"] = st.next_id("rev").replace(":", "")
                if parent_rev and f["rev"] != parent_rev:
                    self._send_json(409, {
                        "error_summary": "path_write/conflict/file/.",
                        "error": {".tag": "path_write", "path_write": {".tag": "conflict", "conflict": {".tag": "file"}}},
                    })
                    return
                pl = f["path_lower"]
                fid = f["id"]
                st.files.pop(pl, None)
                st.files_by_id.pop(fid, None)
                for u in [u for u, m in st.shared_links.items() if m["file_id"] == fid]:
                    st.shared_links.pop(u, None)
                self._send_json(200, {"metadata": {k: v for k, v in f.items() if k != "data"}})
            return

        if path == "/2/sharing/create_shared_link_with_settings":
            body = self._read_json()
            locator = body.get("path", "")
            with st.lock:
                _, info = self._require_auth()
                if not info:
                    return
                st.counts["share_create"] += 1
                if st.share_create_500_once:
                    st.share_create_500_once = False
                    self._send_json(500, {"error_summary": "internal_error"})
                    return
                f = self._resolve_file(locator)
                if not f:
                    self._send_json(409, {
                        "error_summary": "path/not_found/.",
                        "error": {".tag": "path", "path": {".tag": "not_found"}},
                    })
                    return
                if st.force_share_already_exists_once:
                    st.force_share_already_exists_once = False
                    rlkey = secrets.token_hex(8)
                    url = f"{st.base_url}/scl/fi/{urllib.parse.quote(f['id'])}/{urllib.parse.quote(f['name'])}?rlkey={rlkey}&dl=0"
                    st.shared_links[url] = {
                        "file_id": f["id"],
                        "path_lower": f["path_lower"],
                        "visibility": "public",
                        "rlkey": rlkey,
                    }
                    self._send_json(409, {
                        "error_summary": "shared_link_already_exists/.",
                        "error": {".tag": "shared_link_already_exists"},
                    })
                    return
                for u, m in st.shared_links.items():
                    if m["file_id"] == f["id"]:
                        self._send_json(409, {
                            "error_summary": "shared_link_already_exists/.",
                            "error": {".tag": "shared_link_already_exists"},
                        })
                        return
                rlkey = secrets.token_hex(8)
                url = f"{st.base_url}/scl/fi/{urllib.parse.quote(f['id'])}/{urllib.parse.quote(f['name'])}?rlkey={rlkey}&dl=0"
                vis = "team_only" if st.share_team_only else "public"
                st.shared_links[url] = {
                    "file_id": f["id"],
                    "path_lower": f["path_lower"],
                    "visibility": vis,
                    "rlkey": rlkey,
                }
                link_resp = {
                    ".tag": "file",
                    "url": url,
                    "id": f["id"],
                    "rev": f["rev"],
                    "name": f["name"],
                    "path_lower": f["path_lower"],
                    "link_permissions": {
                        "resolved_visibility": {".tag": vis},
                        "effective_audience": {".tag": vis},
                    },
                }
                if st.omit_share_link_fields_once:
                    for key_to_omit in st.omit_share_link_fields_once:
                        link_resp.pop(key_to_omit, None)
                    st.omit_share_link_fields_once = []
                if st.mutate_file_rev_after_share_create:
                    target = st.mutate_file_rev_after_share_create
                    st.mutate_file_rev_after_share_create = None
                    tf = self._resolve_file(target)
                    if tf:
                        tf["rev"] = st.next_id("rev").replace(":", "")
                self._send_json(200, link_resp)
            return

        if path == "/2/sharing/list_shared_links":
            body = self._read_json()
            locator = body.get("path", "")
            with st.lock:
                _, info = self._require_auth()
                if not info:
                    return
                if st.malform_next_list_links:
                    kind = st.malform_next_list_links
                    st.malform_next_list_links = None
                    if kind == "missing_links":
                        self._send_json(200, {"has_more": False})
                    elif kind == "has_more_no_cursor":
                        self._send_json(200, {"links": [], "has_more": True})
                    else:
                        self._send_text(200, "not-json", "application/json")
                    return
                f = self._resolve_file(locator)
                links = []
                if f:
                    for u, m in st.shared_links.items():
                        if m["file_id"] == f["id"]:
                            entry = {
                                ".tag": "file",
                                "url": u,
                                "id": f["id"],
                                "rev": f["rev"],
                                "name": f["name"],
                                "path_lower": f["path_lower"],
                                "link_permissions": {
                                    "resolved_visibility": {".tag": m["visibility"]},
                                    "effective_audience": {".tag": m["visibility"]},
                                },
                            }
                            if st.omit_list_link_fields_once:
                                for key_to_omit in st.omit_list_link_fields_once:
                                    entry.pop(key_to_omit, None)
                                st.omit_list_link_fields_once = []
                            elif st.omit_share_link_fields_once:
                                for key_to_omit in st.omit_share_link_fields_once:
                                    entry.pop(key_to_omit, None)
                                st.omit_share_link_fields_once = []
                            links.append(entry)
                self._send_json(200, {"links": links, "has_more": False})
            return

        if path == "/2/sharing/revoke_shared_link":
            body = self._read_json()
            url = body.get("url", "")
            with st.lock:
                _, info = self._require_auth()
                if not info:
                    return
                st.counts["share_revoke"] += 1
                if st.share_revoke_fail_once:
                    st.share_revoke_fail_once = False
                    self._send_json(500, {"error_summary": "internal_error"})
                    return
                if url not in st.shared_links:
                    self._send_json(409, {
                        "error_summary": "shared_link_not_found/.",
                        "error": {".tag": "shared_link_not_found"},
                    })
                    return
                st.shared_links.pop(url, None)
            self._send_text(200, "null", "application/json")
            return

        self._send_text(404, "unknown endpoint")


class ReusableThreadedServer(socketserver.ThreadingMixIn, http.server.HTTPServer):
    allow_reuse_address = True
    daemon_threads = True
    request_queue_size = 64


def main():
    port = int(sys.argv[1]) if len(sys.argv) > 1 else 0
    httpd = ReusableThreadedServer(("127.0.0.1", port), Handler)
    actual_port = httpd.server_address[1]
    httpd.state = State(actual_port)
    print(f"READY {actual_port}", flush=True)
    try:
        httpd.serve_forever(poll_interval=0.1)
    except KeyboardInterrupt:
        pass
    finally:
        httpd.server_close()


if __name__ == "__main__":
    main()
