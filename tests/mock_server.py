#!/usr/bin/env python3
"""Local stand-in for the fcuba.net API and for HTTP edge cases."""
import json
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

KEY = "good-key"
ALICE = {"kind": "member", "id": 1, "username": "alice", "isBot": False}
WHEN = "2026-01-02T03:04:05.000Z"


def thread(tid, title, sticky):
    return {"id": tid, "title": title, "replyCount": 2, "isSticky": sticky,
            "bumpedAt": None if sticky else WHEN, "author": ALICE}


FIXTURES = {
    "/api/v1/nodes": {"items": [
        {"id": 43, "type": "category", "depth": 0, "title": "Comunidad", "threadCount": 0},
        {"id": 44, "type": "forum", "depth": 1, "title": "Foro\tLibre", "threadCount": 7}]},
    "/api/v1/nodes/44/threads": {"total": 21, "sticky": [thread(9, "Fijo", True)],
                                 "items": [thread(10, "Normal \x1b[31m", False),
                                           dict(thread(11, "Anon", False), bumpedAt=None,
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
PRIVATE = ("/api/v1/me", "/api/v1/notifications", "/api/v1/conversations")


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

    def do_POST(self):
        body = self.rfile.read(int(self.headers["Content-Length"]))
        fields = [self.command, self.headers["Content-Type"], self.headers["Authorization"],
                  self.headers["User-Agent"], self.headers["Accept"]]
        self.send(200, "|".join(fields).encode() + b"|" + body)

    def do_GET(self):
        path, _, query = self.path.partition("?")
        if path.startswith("/test/"):
            self.edge_case(path[len("/test/"):])
        else:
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
        elif name == "401":
            self.send_data(401, {"error": {"message": "no"}})
        else:
            self.send_data(404, {"error": {"message": "nada"}})

    def api(self, path, query):
        auth = self.headers["Authorization"]
        private = path.startswith(PRIVATE)
        if auth not in (None, "Bearer " + KEY) or (private and auth is None):
            self.send_data(401, {"error": {"message": "unauthorized"}})
        elif path == "/api/v1/me":
            self.send_data(200, {"user": {"id": 1, "username": "tester"}})
        elif path in FIXTURES:
            pages = PAGE2 if "page=2" in query.split("&") and path in PAGE2 else FIXTURES
            data = dict(pages[path])
            if path == "/api/v1/search":
                data["query"] = query
                if query == "q=falsa&limit=20":
                    data["items"] = [{"post": {"id": 300, "excerpt": "x"}, "thread": {"id": 13, "title": "Falsa"}}]
                elif query != "q=hola%20mundo&limit=20":
                    data["items"] = []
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
