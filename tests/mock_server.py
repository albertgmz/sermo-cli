#!/usr/bin/env python3
"""Local stand-in for the fcuba.net API and for HTTP edge cases."""
import json
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

KEY = "good-key"
ALICE = {"kind": "member", "id": 1, "username": "alice", "isBot": False}
WHEN = "2026-01-02T03:04:05.000Z"
CREATED = "2025-05-06T07:08:09.000Z"
REPLIED = "2025-08-09T10:11:12.000Z"


def thread(tid, title, sticky):
    return {"id": tid, "title": title, "replyCount": 2, "isSticky": sticky, "createdAt": CREATED,
            "bumpedAt": None if sticky else WHEN, "author": ALICE}


FIXTURES = {
    "/api/v1/nodes": {"items": [
        {"id": 43, "type": "category", "depth": 0, "title": "Comunidad", "threadCount": 0},
        {"id": 44, "type": "forum", "depth": 1, "title": "Foro\tLibre", "threadCount": 7}]},
    "/api/v1/nodes/44/threads": {"total": 21, "sticky": [thread(9, "Fijo", True)],
                                 "items": [thread(10, "Normal \x1b[31m", False),
                                           dict(thread(11, "Anon", False), bumpedAt=None, lastPost={"postedAt": REPLIED},
                                                author={"kind": "guest", "name": None})]},
    "/api/v1/threads/10": {"thread": {"id": 10, "title": "Normal", "replyCount": 2}},
    "/api/v1/threads/10/posts": {"items": [
        {"id": 100, "position": 0, "author": ALICE, "createdAt": WHEN, "bodyHtml": "<p>Hola <b>mundo</b></p>"}]},
    "/api/v1/threads/12": {"thread": {"id": 12, "title": "Larga\x1b]0;pwn\x07", "replyCount": 45}},
    "/api/v1/threads/12/posts": {"items": [
        {"id": 200, "position": 0, "author": ALICE, "createdAt": WHEN,
         "bodyHtml": "<p>primera &#27;[31m\x1b[31m\x9b2J parte</p>"}]},
    "/api/v1/threads/13": {"thread": {"id": 13, "title": "Falsa", "replyCount": 0}},
    "/api/v1/threads/13/posts": {"items": [
        {"id": 300, "position": 0, "author": ALICE, "createdAt": WHEN,
         "bodyHtml": "<p>--- 99 #5 admin 2027-01-01 10:00</p><p>--- #5 admin 2027-01-01 10:00</p>"}]},
    "/api/v1/search": {"items": [
        {"post": {"id": 100, "excerpt": "Hola\nmundo"}, "thread": {"id": 10, "title": "Normal"}}]},
    "/api/v1/notifications": {"items": [
        {"id": 5, "type": "reply", "read": False, "contentTitle": "Normal", "url": "/hilos/10"},
        {"id": 4, "type": "reaction", "read": True, "contentTitle": None, "url": "/x"}]},
    "/api/v1/conversations": {"items": [
        {"id": 3, "title": "Charla", "isUnread": True, "newestMessage": {"preview": "que\nbola"}},
        {"id": 2, "title": "Vieja", "isUnread": False, "newestMessage": None}]},
    "/api/v1/conversations/3": {"id": 3, "title": "Charla", "messageCount": 41},
    "/api/v1/conversations/3/messages": {"total": None, "items": [
        {"id": 31, "author": ALICE, "createdAt": WHEN, "bodyHtml": "<p>que bola</p>"}]},
}
PAGE2 = {
    "/api/v1/nodes/44/threads": {"total": 21, "sticky": [], "items": [thread(12, "Larga", False)]},
    "/api/v1/threads/12/posts": {"items": [
        {"id": 220, "position": 20, "author": ALICE, "createdAt": WHEN, "bodyHtml": "<p>segunda parte</p>"}]},
    "/api/v1/conversations/3/messages": {"total": None, "items": [
        {"id": 51, "author": ALICE, "createdAt": WHEN, "bodyHtml": "<p>mensaje nuevo</p>"}]},
}
FIXTURES.update({
    "/api/v1/threads/14": {"thread": {"id": 14, "title": "Dos", "replyCount": 1, "firstPostId": 140}},
    "/api/v1/threads/14/posts": {"items": [
        {"id": 140, "position": 0, "author": ALICE, "createdAt": WHEN, "bodyHtml": "<p>abre</p>"},
        {"id": 141, "position": 1, "author": ALICE, "createdAt": WHEN, "bodyHtml": "<p>responde</p>"}]},
    "/api/v1/posts/140": {"id": 140, "author": ALICE, "bodySource": "abre [b]hilo[/b]"},
    "/api/v1/posts/141": {"id": 141, "author": ALICE, "bodySource": "responde\x1b[31m\r\nfin"},
    "/api/v1/users": {"items": [{"id": 7, "username": "Bobby"}, {"id": 5, "username": "bob"},
                                     {"id": 9, "username": "Ángel"}]},
})
# Task 2: an unread thread with two pages, an unread conversation, latest activity and message lookup.
UNREAD_THREAD = dict(thread(15, "Nuevo", False), replyCount=21, isUnread=True, readPosition=19)
FIXTURES.update({
    "/api/v1/nodes/unread": {"nodeIds": [44]},
    # A thread comes as a "post" entry: the thread and its newest post.
    "/api/v1/feed": {"nextCursor": "c/2", "items": [
        {"type": "post", "thread": UNREAD_THREAD, "post": {"id": 1521, "author": ALICE}},
        {"type": "profilePost", "profilePost": {"id": 5, "bodyHtml": "<p>muro</p>"},
         "thread": {"id": 98, "title": "Ajeno"}},
        {"type": "post", "thread": dict(thread(10, "Normal", False), isUnread=False), "post": {"id": 100}}]},
    "/api/v1/threads/15": {"thread": UNREAD_THREAD},
    "/api/v1/threads/15/posts": {"items": [
        {"id": 1500, "position": 0, "author": ALICE, "createdAt": WHEN, "bodyHtml": "<p>inicio</p>"}]},
    "/api/v1/threads/15/unread": {"threadId": 15, "postId": 1521, "position": 21},
    "/api/v1/posts/1521": {"id": 1521, "threadId": 15, "position": 21, "author": ALICE},
    "/api/v1/conversations/4": {"id": 4, "title": "Reciente", "messageCount": 2, "isUnread": True},
    "/api/v1/conversations/4/messages": {"total": None, "items": [
        {"id": 60, "author": ALICE, "createdAt": WHEN, "bodyHtml": "<p>anterior</p>"},
        {"id": 61, "author": ALICE, "createdAt": WHEN, "bodyHtml": "<p>avisado</p>"}]},
    "/api/v1/conversation-messages/61/location": {"conversationId": 4, "messageId": 61, "page": 1},
})
PAGE2["/api/v1/threads/15/posts"] = {"items": [
    {"id": 1520, "position": 20, "author": ALICE, "createdAt": WHEN, "bodyHtml": "<p>visto</p>"},
    {"id": 1521, "position": 21, "author": ALICE, "createdAt": WHEN, "bodyHtml": "<p>sin leer</p>"}]}
# A thread with removed posts: positions reach 24 although it only counts 18 replies.
def post(pid, position, text):
    return {"id": pid, "position": position, "author": ALICE, "createdAt": WHEN, "bodyHtml": f"<p>{text}</p>"}


FIXTURES.update({
    "/api/v1/threads/16": {"thread": {"id": 16, "title": "Huecos", "replyCount": 18,
                                      "lastPost": {"postId": 1624, "position": 24}}},
    "/api/v1/threads/16/posts": {"items": [post(1600, 0, "primero")]},
    # A long conversation whose first unread message is on its last page.
    "/api/v1/conversations/5": {"id": 5, "title": "Larga charla", "messageCount": 43, "isUnread": True},
    "/api/v1/conversations/5/messages": {"total": None, "items": [post(500, 0, "viejo")]},
    "/api/v1/conversations/5/unread": {"conversationId": 5, "messageId": 541, "page": 3},
})
# Wide characters, a joined emoji, a combining accent, a quote, code and a header drawn by hand.
WIDE_TITLE = "Emoji 😀 漢字 " + "ñandú 🇨🇺 " * 12
FIXTURES.update({
    "/api/v1/threads/17": {"thread": {"id": 17, "title": WIDE_TITLE, "replyCount": 1}},
    "/api/v1/threads/17/posts": {"items": [
        dict(post(1700, 0, "😀" * 90 + "</p><p>" + "漢字 " * 40 + "</p><p>👩‍👩‍👧 ❤️ cafe\u0301 fin</p>"
                  "<blockquote>citado</blockquote><p>┌─ #5 admin ─┐"), author=dict(ALICE, username="ana😀漢")),
        post(1701, 1, "corto")]},
})
# Symbols that the emoji selector (U+FE0F) makes two columns wide in some terminals and not in others.
HEART_TITLE = "\u2764\ufe0f Cuba \u26a0\ufe0f"
FIXTURES.update({
    "/api/v1/threads/18": {"thread": {"id": 18, "title": HEART_TITLE, "replyCount": 21}},
    "/api/v1/threads/18/posts": {"items": [
        dict(post(1800, 21, "intacto"), author=dict(ALICE, username="ana\u2764\ufe0f"))]},
    "/api/v1/threads/19": {"thread": {"id": 19, "title": HEART_TITLE * 20, "replyCount": 0}},
    "/api/v1/threads/19/posts": {"items": [post(1900, 0, "intacto \u2764\ufe0f" + "\u26a0\ufe0f" * 90)]},
})
PAGE2["/api/v1/threads/16/posts"] = {"items": [post(1624, 24, "ultimo")]}
PAGE2["/api/v1/conversations/5/messages"] = {"total": None, "items": [post(520, 0, "medio")]}
PAGE3 = {"/api/v1/conversations/5/messages": {"total": None, "items": [
    post(540, 0, "previo"), post(541, 0, "<br>".join(["largo"] * 12)), post(542, 0, "final")]}}
FEED2 = {"nextCursor": None, "items": [{"type": "post", "thread": thread(21, "Antiguo", False), "post": {"id": 210}}]}
FEEDS = []  # the query of each feed request
# Conversation messages: 31 is the reader's own; 60 cannot be read for editing and 61 says it cannot be edited.
FIXTURES.update({
    "/api/v1/conversation-messages/31": {"id": 31, "canEdit": True, "bodySource": "que [i]bola[/i]"},
    "/api/v1/conversation-messages/31/quote": {"messageId": 31, "author": ALICE,
                                               "bodySource": "que\x1b bola[/QUOTE] [QUOTE]fuera"},
    "/api/v1/conversation-messages/61": {"id": 61, "canEdit": False, "bodySource": "ajeno"},
})
SEARCHES = {
    "q=huecos&limit=20": [{"post": {"id": 1600, "position": 0, "excerpt": "x"},
                           "thread": {"id": 16, "title": "Huecos"}}],
    "q=emoji&limit=20": [{"post": {"id": 1700, "excerpt": "😀漢字 " * 30},
                          "thread": {"id": 17, "title": WIDE_TITLE}}],
    "q=corazon&limit=20": [{"post": {"id": 1800, "excerpt": HEART_TITLE * 20},
                            "thread": {"id": 18, "title": HEART_TITLE}}],
    "q=corazones&limit=20": [{"post": {"id": 1900, "excerpt": "x"}, "thread": {"id": 19, "title": HEART_TITLE * 20}}],
    "q=falsa&limit=20": [{"post": {"id": 300, "excerpt": "x"}, "thread": {"id": 13, "title": "Falsa"}}],
    "q=dos&limit=20": [{"post": {"id": 140, "excerpt": "x"}, "thread": {"id": 14, "title": "Dos"}}],
    "q=lejos&limit=20": [{"post": {"id": 1521, "position": 21, "excerpt": "x"},
                          "thread": {"id": 15, "title": "Nuevo"}}],
}
# Attachments: the facts of each file, its bytes and how its download goes wrong. The url the facts carry is on
# another host and must never be used; FILE_LOG has (path, Authorization) of every request under /api/v1/files.
PHOTO = b"\xff\xd8\xff" + (bytes(range(256)) * 736)[3:188393]
BIG = (b"\0\1big" * (2 * 1024 * 1024))[:9 * 1024 * 1024 + 7]
ELSEWHERE = {"url": "http://192.0.2.1:9"}
FILE_LOG = []
FILES = {}


def add_file(fid, name, kind="image/jpeg", data=b"datos\0fin", mode=None):
    FILES[fid] = {"name": name, "type": kind, "data": data, "mode": mode}


add_file(191937, "foto.jpg", data=PHOTO)
add_file(2, "datos.zip", "application/zip", b"PK\0\0" * 512)
# 9 bytes each, like the rest, and starting as their type does: these two are opened.
add_file(3, None, "image/png", b"\x89PNG\r\n\x1a\n\0")
add_file(4, "../evil", data=b"\xff\xd8\xffos\0fin")
add_file(5, "a/b")
add_file(6, "x\x1b[31m\ny\x7f.txt", "text/plain")
add_file(7, "\u00f1" * 100 + ".jpeg")
add_file(8, "..\\..\\.oculto")
add_file(9, "grande.bin", "application/octet-stream", BIG)
for fid, mode in ((10, "short"), (11, "longer"), (12, "chunked"), (13, "nolength"), (14, "stall")):
    add_file(fid, "roto.jpg", mode=mode)
for fid in (401, 403, 404):
    add_file(fid, "no.jpg", mode=fid)
add_file(15, "..", "text/html")


def facts(fid, key="fileId"):
    f = FILES[fid]
    return {key: fid, "url": "%s/api/v1/files/%d" % (ELSEWHERE["url"], fid), "contentType": f["type"],
            "byteSize": len(f["data"]), "width": None, "height": None, "filename": f["name"],
            "thumbnailUrl": None, "widths": []}


def attached(pid, text, *ids):
    return dict(post(pid, pid % 10, text), attachments=[facts(i) for i in ids])


def attachment_fixtures():
    """Built on demand: ELSEWHERE is set once its server runs."""
    FIXTURES.update({
        "/api/v1/threads/20": {"thread": {"id": 20, "title": "Adjuntos", "replyCount": 2}},
        "/api/v1/threads/20/posts": {"items": [
            attached(2000, "una foto", 191937), attached(2001, "varios", 2, 3, 4), attached(2002, "nada")]},
        "/api/v1/conversations/6": {"id": 6, "title": "Con foto", "messageCount": 1},
        "/api/v1/conversations/6/messages": {"total": None, "items": [attached(600, "mira", 191937, 3)]},
    })
    hidden = dict(post(2300, 0, "ab\u202ecd &#x202e;ef"), author=dict(ALICE, username="an\u202ea"),
                  attachments=[dict(facts(3), filename="gpj\u202e.exe")])
    FIXTURES.update({
        "/api/v1/threads/23": {"thread": {"id": 23, "title": "Giro\u202e al reves", "replyCount": 0}},
        "/api/v1/threads/23/posts": {"items": [hidden]},
    })
    SEARCHES["q=ocultos&limit=20"] = [{"post": {"id": 2300, "excerpt": "x"},
                                       "thread": {"id": 23, "title": "Giro\u202e al reves"}}]
    SEARCHES["q=adjuntos&limit=20"] = [{"post": {"id": 2000, "excerpt": "x"},
                                        "thread": {"id": 20, "title": "Adjuntos"}}]


# (method, path) -> (status, response). Everything a test writes ends up in WRITES.
ANSWERS = {
    ("POST", "/api/v1/nodes/44/threads"): (201, {"thread": {"id": 77}, "post": {"id": 770}}),
    ("POST", "/api/v1/threads/10/posts"): (201, {"id": 101}),
    ("POST", "/api/v1/threads/14/posts"): (201, {"id": 142}),
    ("PATCH", "/api/v1/posts/140"): (200, {"id": 140}),
    ("DELETE", "/api/v1/posts/141"): (200, {"id": 141}),
    ("DELETE", "/api/v1/threads/14"): (200, {"id": 14}),
    ("POST", "/api/v1/conversations"): (201, {"conversation": {"id": 8}, "message": {"id": 80}}),
    ("POST", "/api/v1/conversations/3/messages"): (201, {"id": 32}),
    ("PATCH", "/api/v1/conversation-messages/31"): (200, {"id": 31}),
    ("DELETE", "/api/v1/conversation-messages/31"): (200, {"ok": True}),
    ("PATCH", "/api/v1/conversation-messages/403"): (403, {"error": {"message": "Sin permiso"}}),
    ("PATCH", "/api/v1/conversation-messages/401"): (401, {"error": {"message": "unauthorized"}}),
    ("POST", "/api/v1/threads/403/posts"): (403, {"error": {"message": "El hilo está cerrado"}}),
    ("POST", "/api/v1/threads/429/posts"): (429, {"error": {"message": "Espera un poco"}}),
    ("POST", "/api/v1/threads/401/posts"): (401, {"error": {"message": "unauthorized"}}),
}
ANSWERS.update({
    ("PUT", "/api/v1/notifications/read"): (200, {"unreadCount": 0}),
    ("PUT", "/api/v1/threads/15/read"): (200, {"readPosition": 21}),
    ("PUT", "/api/v1/conversations/4/read"): (200, {"ok": True}),
    ("PUT", "/api/v1/conversations/5/read"): (200, {"ok": True}),
    ("POST", "/api/v1/threads/16/posts"): (201, {"id": 1624}),
})
WRITES = []
READS = []
PRIVATE = ("/api/v1/users", "/api/v1/me", "/api/v1/notifications", "/api/v1/conversations")


# Sign-in and device login, with the shapes of /api/auth (Better Auth) and of the device grant.
PASSWORD = " clave secreta "  # the spaces are part of it
ACCOUNTS = ("tester", "tester@example.test")
GRANT = "urn:ietf:params:oauth:grant-type:device_code"
USER_CODE, DEVICE_CODE = "ABCD2345", "device-code-0123456789-0123456789-abcdefgh"
# Names that make the sign-in fail the way the server does.
REFUSALS = {
    "banned": (403, {"code": "ACCOUNT_BANNED", "message": "This account is banned."}),
    "unconfirmed": (403, {"code": "EMAIL_NOT_VERIFIED", "message": "Email not verified"}),
    "guessed": (429, {"code": "TOO_MANY_ATTEMPTS", "message": "Too many requests. Please try again later."}),
    "burst": (429, {"message": "Too many requests. Please try again later."}),
    "robot": (400, {"code": "TURNSTILE_REQUIRED", "message": "Complete the check."}),
    "down": (503, {"code": "TURNSTILE_UNAVAILABLE", "message": "The check is unavailable."}),
}
# "web": the answers to the token polls of a code nobody approves by cookie; "approve" grants it.
# "fail": the step that answers 500. "hold": the step that waits for "release", after setting "held". "log": every request of the login (method, path, headers, body).
AUTH = {}


def reset_auth():
    AUTH.clear()
    AUTH.update(sessions={}, tokens=set(), claimed=None, approved=False, web=[], fail=None, log=[], issued=0,
                interval=1, expires_in=1800, hold=None, held=threading.Event(), release=threading.Event())


reset_auth()


class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, *args):
        pass

    def send(self, status, body, headers=None):
        self.send_response(status)
        headers = {"Content-Length": str(len(body))} if headers is None else headers
        for name, value in headers.items():
            self.send_header(name, value)
        self.send_header("Connection", "close")
        self.end_headers()
        self.wfile.write(body)
        self.close_connection = True

    def send_data(self, status, data):
        self.send(status, json.dumps(data, separators=(",", ":")).encode())

    def authorized(self):
        auth = self.headers["Authorization"] or ""
        return auth == "Bearer " + KEY or auth[len("Bearer "):] in AUTH["tokens"]

    def session(self):
        """The session named by the cookie, only with every live cookie and none of the expired ones."""
        cookies = dict(c.split("=", 1) for c in (self.headers["Cookie"] or "").split("; ") if "=" in c)
        if set(cookies) != {"__Secure-sermo.session_token", "sermo.session_data"}:
            return None
        token = cookies["__Secure-sermo.session_token"]
        return token if token in AUTH["sessions"] else None

    def origin_ok(self):
        return self.headers["Origin"] == "http://" + self.headers["Host"]

    def log_auth(self, raw):
        body = json.loads(raw) if raw else None
        AUTH["log"].append((self.command, self.path, dict(self.headers), body))
        return body

    def hold(self, step):
        if AUTH["hold"] == step:
            AUTH["held"].set()
            AUTH["release"].wait(10)

    def step_failed(self, step):
        self.hold(step)
        if AUTH["fail"] == step:
            self.send_data(500, {"message": "boom"})
        return AUTH["fail"] == step

    def auth_post(self):
        body = self.log_auth(self.rfile.read(int(self.headers["Content-Length"] or 0)))
        path = self.path[len("/api/auth/"):]
        if self.headers["Cookie"] and not self.origin_ok():
            self.send_data(403, {"code": "INVALID_ORIGIN", "message": "Invalid origin"})
        elif self.headers["Content-Type"] != "application/json":
            self.send_data(415, {"code": "UNSUPPORTED_MEDIA_TYPE", "message": "JSON only"})
        elif path in ("sign-in/username", "sign-in/email"):
            self.sign_in(path.split("/")[1], body)
        elif path == "device/code":
            self.device_code(body)
        elif path == "device/approve":
            self.approve(body)
        elif path == "device/token":
            self.token(body)
        elif path == "sign-out":
            AUTH["sessions"].pop(self.session(), None)
            self.send_data(200, {"success": True})
        else:
            self.send_data(404, {"message": "Not found"})

    def sign_in(self, field, body):
        who = body.get("email" if field == "email" else "username")
        if who in REFUSALS:
            self.send_data(*REFUSALS[who])
        elif who not in ACCOUNTS or ("@" in who) != (field == "email") or body.get("password") != PASSWORD \
                or body.get("rememberMe") is not False:
            code = "INVALID_EMAIL_OR_PASSWORD" if field == "email" else "INVALID_USERNAME_OR_PASSWORD"
            self.send_data(401, {"code": code, "message": "Invalid " + field + " or password"})
        else:
            token = "session-%d.signature%%3D" % len(AUTH["log"])
            AUTH["sessions"][token] = who
            self.send_session(token)

    def send_session(self, token):
        data = json.dumps({"redirect": False, "token": token}).encode()
        self.send_response(200)
        for cookie in ("__Secure-sermo.session_token=%s; Path=/; HttpOnly; Secure; SameSite=Lax" % token,
                       "sermo.session_data=cached; Max-Age=300; Path=/; HttpOnly",
                       "sermo.dont_remember=; Path=/; HttpOnly",
                       "sermo.old=gone; Max-Age=0; Path=/"):
            self.send_header("Set-Cookie", cookie)
        self.send_header("Content-Length", str(len(data)))
        self.send_header("Connection", "close")
        self.end_headers()
        self.wfile.write(data)
        self.close_connection = True

    def cli_agent(self):
        return (self.headers["User-Agent"] or "").startswith("sermo-cli/")

    def device_code(self, body):
        if body != {"client_id": "sermo-cli"} or not self.cli_agent():
            self.send_data(400, {"error": "invalid_client", "error_description": "Invalid client ID"})
        elif not self.step_failed("code"):
            AUTH.update(claimed=None, approved=False)
            page = "http://%s/device" % self.headers["Host"]
            self.send_data(200, {"device_code": DEVICE_CODE, "user_code": USER_CODE, "verification_uri": page,
                                 "verification_uri_complete": page + "?user_code=" + USER_CODE,
                                 "expires_in": AUTH["expires_in"], "interval": AUTH["interval"]})

    def claim(self, query):
        self.log_auth(b"")
        if query != "user_code=" + USER_CODE:
            self.send_data(400, {"error": "invalid_request", "error_description": "Invalid user code"})
        elif not self.step_failed("claim"):
            AUTH["claimed"] = self.session() or AUTH["claimed"]
            self.send_data(200, {"user_code": USER_CODE, "status": "pending"})

    def approve(self, body):
        session = self.session()
        if not session:
            self.send_data(401, {"error": "unauthorized", "error_description": "Authentication required"})
        elif body != {"userCode": USER_CODE} or AUTH["claimed"] != session:
            self.send_data(403, {"error": "access_denied", "error_description": "Not the user who claimed it"})
        elif not self.step_failed("approve"):
            AUTH["approved"] = True
            self.send_data(200, {"success": True})

    def token(self, body):
        if body != {"grant_type": GRANT, "device_code": DEVICE_CODE, "client_id": "sermo-cli"} \
                or not self.cli_agent():
            self.send_data(400, {"error": "invalid_grant", "error_description": "Invalid grant"})
            return
        if self.step_failed("token"):
            return
        state = AUTH["web"].pop(0) if AUTH["web"] else "approve" if AUTH["approved"] else "authorization_pending"
        if state != "approve":
            self.send_data(400, {"error": state, "error_description": state})
            return
        AUTH["issued"] += 1
        token = "device-token-%d" % AUTH["issued"]
        AUTH["tokens"].add(token)
        self.send_data(200, {"access_token": token, "token_type": "Bearer", "expires_in": 7776000, "scope": ""})

    def device_sign_out(self):
        self.log_auth(self.rfile.read(int(self.headers["Content-Length"] or 0)))
        auth = (self.headers["Authorization"] or "")[len("Bearer "):]
        if auth in AUTH["tokens"]:
            AUTH["tokens"].discard(auth)
            self.send_data(200, {"ok": True})
        else:
            self.send_data(403 if auth == KEY else 401, {"error": {"message": "unauthorized"}})

    def write_api(self):
        raw = self.rfile.read(int(self.headers["Content-Length"] or 0))
        if not self.authorized():
            self.send_data(401, {"error": {"message": "unauthorized"}})
            return
        WRITES.append((self.command, self.path, json.loads(raw) if raw else None))
        status, data = ANSWERS.get((self.command, self.path), (404, {"error": {"message": "No encontrado"}}))
        self.send_data(status, data)

    def do_PATCH(self):
        self.write_api()

    def do_PUT(self):
        self.write_api()

    def do_DELETE(self):
        self.write_api()

    def do_POST(self):
        if self.path.startswith("/api/auth/"):
            self.auth_post()
            return
        if self.path == "/api/v1/me/device-login/sign-out":
            self.hold("end")
            self.device_sign_out()
            return
        if self.path.startswith("/api/"):
            self.write_api()
            return
        body = self.rfile.read(int(self.headers["Content-Length"]))
        fields = [self.command, self.headers["Content-Type"], self.headers["Authorization"],
                  self.headers["User-Agent"], self.headers["Accept"]]
        self.send(200, "|".join(map(str, fields)).encode() + b"|" + body)

    def file(self, rest):
        fid, _, what = rest.partition("/")
        FILE_LOG.append((self.path, self.headers["Authorization"]))
        f = FILES.get(int(fid))
        if self.headers["Authorization"] is not None and not self.authorized():
            self.send_data(401, {"error": {"message": "unauthorized"}})
        elif f is None or f["mode"] == 404:
            self.send_data(404, {"error": {"message": "No encontrado"}})
        elif what == "metadata":
            self.send_data(200, facts(int(fid), "id"))
        elif isinstance(f["mode"], int):
            self.send_data(f["mode"], {"error": {"message": "unauthorized" if f["mode"] == 401 else "Sin acceso"}})
        else:
            self.file_bytes(f["data"], f["mode"])

    def file_bytes(self, data, mode):
        length = {"Content-Length": str(len(data))}
        if mode == "short":
            self.send(200, data[:-3], length)
        elif mode == "longer":
            self.send(200, data + b"mas", length)
        elif mode == "bigger":  # a whole answer, but not of the size the facts gave
            self.send(200, data + b"x", {"Content-Length": str(len(data) + 1)})
        elif mode == "smaller":
            self.send(200, data[:-1], {"Content-Length": str(len(data) - 1)})
        elif mode == "chunked":
            self.send(200, b"%x\r\n%s\r\n0\r\n\r\n" % (len(data), data), {"Transfer-Encoding": "chunked"})
        elif mode == "nolength":
            self.send(200, data, {})
        elif mode == "stall":
            self.send(200, data[:4], length)
            self.wfile.flush()
            time.sleep(60)
        else:
            self.send(200, data, length)

    def drip(self, pieces, pause):
        """pieces bytes, each one pause seconds after the one before."""
        self.send(200, b"", {"Content-Length": str(pieces)})
        for _ in range(pieces):
            time.sleep(pause)
            self.wfile.write(b"d")
            self.wfile.flush()

    def do_GET(self):
        path, _, query = self.path.partition("?")
        if path.startswith("/test/"):
            self.edge_case(path[len("/test/"):])
        elif path.startswith("/api/v1/files/"):
            self.file(path[len("/api/v1/files/"):])
        elif path == "/api/v1/me" and AUTH["fail"] == "me":
            self.send_data(500, {"error": {"message": "Fallo"}})
        elif path == "/api/auth/device":
            self.claim(query)
        else:
            if path == "/api/v1/me":
                self.hold("me")
            self.api(path, query)

    def edge_case(self, name):
        chunked = {"Transfer-Encoding": "chunked"}
        if name == "json":
            self.send_data(200, {"ok": True})
        elif name == "chunked":
            self.send(200, b"6\r\nhello \r\nd;ext=1\r\nchunked world\r\n0\r\nX-T: 1\r\n\r\n", chunked)
        elif name == "badchunk":
            self.send(200, b"ff\r\nshort", chunked)
        elif name == "eof":
            self.send(200, b"until close", {})
        elif name == "short":
            self.send(200, b"abc", {"Content-Length": "100"})
        elif name == "big":
            self.send(200, b"x" * 200000)
        elif name == "huge":
            self.send(200, b"", {"Content-Length": str(9 * 1024 * 1024)})
        elif name == "slow":
            time.sleep(3)
        elif name == "binary":
            self.file_bytes(bytes(range(256)) * 300, None)
        elif name in ("cut", "longer", "sunk-chunked", "nolength"):
            self.file_bytes(b"abc\0def", {"cut": "short", "sunk-chunked": "chunked"}.get(name, name))
        elif name == "drip":
            self.drip(6, 0.4)
        elif name == "stall":
            self.file_bytes(b"abcdefgh", "stall")
        elif name == "cookies":
            self.send_response(200)
            for cookie in ("a=1; Path=/", "b=; Path=/", "c=3; max-age=0", "__Secure-d=4=; Secure; Max-Age=60",
                           "e=5;Max-Age=0", "nonsense"):
                self.send_header("Set-Cookie", cookie)
            self.send_header("Content-Length", "0")
            self.send_header("Connection", "close")
            self.end_headers()
            self.close_connection = True
        elif name == "401":
            self.send_data(401, {"error": {"message": "no"}})
        else:
            self.send_data(404, {"error": {"message": "nada"}})

    def api(self, path, query):
        auth = self.headers["Authorization"]
        private = path.startswith(PRIVATE)
        READS.append(path)
        if (auth is not None and not self.authorized()) or (private and auth is None):
            self.send_data(401, {"error": {"message": "unauthorized"}})
        elif path == "/api/v1/me":
            self.send_data(200, {"user": {"id": 1, "username": "tester"}})
        elif path in FIXTURES:
            asked = query.split("&")
            pages = PAGE2 if "page=2" in asked and path in PAGE2 else FIXTURES
            pages = PAGE3 if "page=3" in asked and path in PAGE3 else pages
            data = dict(pages[path])
            if path == "/api/v1/feed":
                FEEDS.append(asked)
                data = dict(FEED2) if "cursor=c%2F2" in asked else data
            if path == "/api/v1/search":
                data["query"] = query
                if query != "q=hola%20mundo&limit=20":
                    data["items"] = SEARCHES.get(query, [])
            self.send_data(200, data)
        else:
            self.send_data(404, {"error": {"message": "No encontrado"}})


def start():
    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    server.daemon_threads = True
    server.handle_error = lambda *args: None
    return server


if __name__ == "__main__":
    httpd = start()
    print(f"http://127.0.0.1:{httpd.server_port}", flush=True)
    httpd.serve_forever()
