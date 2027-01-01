#!/usr/bin/env python3
"""Runs the C unit tests and the CLI tests against the mock server (no network)."""
import fcntl
import json
import os
import pty
import re
import resource
import select
import signal
import socket
import stat
import struct
import subprocess
import sys
import tempfile
import termios
import threading
import time
import unicodedata
import unittest

import mock_server

BUILD = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "build")
EXPIRED = "Clave API inválida o revocada. Ejecuta: sermo login\n"
ENDED = "La sesión ha terminado o caducado. "
PASSWORD = mock_server.PASSWORD
SIGNED_IN = "Sesión iniciada como tester\n"
WHEN = "2026-01-02 03:04"


def owned(text, server):
    """Config lines with the server of each credential written down."""
    return "".join(line + "\n" + (f"{line.split('=')[0]}_server={server}\n" if line.startswith(("api_key=", "token="))
                                  else "") for line in text.splitlines())


FAKE_EDITOR = """#!/usr/bin/env python3
import json, os, sys
path = sys.argv[1]
with open(path, encoding="utf-8", newline="") as src:
    seen = [path, os.stat(path).st_mode & 0o777, src.read()]
with open(os.environ["FAKE_SEEN"], "w", encoding="utf-8") as out:
    json.dump(seen, out)
if os.path.exists(os.environ["FAKE_REPLY"]):
    with open(os.environ["FAKE_REPLY"], encoding="utf-8") as src, open(path, "w", encoding="utf-8") as out:
        out.write(src.read())
"""


class Cli(unittest.TestCase):
    base = ""

    def setUp(self):
        mock_server.reset_auth()
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.env = dict(os.environ, XDG_CONFIG_HOME=tmp.name, SERMO_BASE_URL=self.base)
        self.config = os.path.join(tmp.name, "sermo", "config")

    def run_cli(self, *args, stdin=""):
        done = subprocess.run([os.path.join(BUILD, "sermo"), *args], input=stdin, env=self.env,
                              capture_output=True, text=True, timeout=30)
        return done.returncode, done.stdout, done.stderr

    def login(self):
        self.assertEqual(self.run_cli("login", "--key", stdin="  good-key \n"),
                         (0, "Sesión iniciada como tester\n", ""))

    def expect(self, args, lines):
        self.assertEqual(self.run_cli(*args), (0, "".join(line + "\n" for line in lines), ""))

    def test_login_saves_private_file_and_logout_removes_it(self):
        self.login()
        self.assertEqual(stat.S_IMODE(os.stat(self.config).st_mode), 0o600)
        self.expect(["whoami"], ["tester"])
        self.expect(["logout"], ["Sesión cerrada"])
        self.assertFalse(os.path.exists(self.config))
        self.expect(["logout"], ["Sesión cerrada"])

    def test_login_refuses_bad_keys(self):
        for key in ("", "\n", "wrong\n", "two words\n", "k" * 300 + "\n"):
            code, out, err = self.run_cli("login", "--key", stdin=key)
            self.assertEqual((code, out), (1, ""), key)
            self.assertTrue(err, key)
            self.assertFalse(os.path.exists(self.config), key)

    def sign_in(self, name="tester", password=PASSWORD):
        return self.run_cli("login", stdin=f"{name}\n{password}\n")

    def saved(self):
        """The config file, each credential checked to be of the server in use."""
        values = self.raw_saved()
        for name in [n for n in ("api_key", "token") if n in values]:
            self.assertEqual(values.pop(name + "_server", None), self.env["SERMO_BASE_URL"], name)
        return values

    def raw_saved(self):
        if not os.path.exists(self.config):
            return {}
        with open(self.config, encoding="utf-8") as src:
            return dict(line.split("=", 1) for line in src.read().splitlines())

    def save(self, text):
        """A config file whose credentials are of the server in use."""
        self.write_config(owned(text, self.env["SERMO_BASE_URL"]))

    def write_config(self, text):
        os.makedirs(os.path.dirname(self.config), exist_ok=True)
        with open(self.config, "w", encoding="utf-8") as out:
            out.write(text)

    def requests(self):
        return [(method, path.split("?")[0][len("/api/"):]) for method, path, _, _ in mock_server.AUTH["log"]]

    def test_password_login_saves_only_the_device_token(self):
        for name, field in (("tester", "username"), ("tester@example.test", "email")):
            mock_server.reset_auth()
            self.assertEqual(self.sign_in(name), (0, SIGNED_IN, ""))
            self.assertEqual(self.requests(), [
                ("POST", "auth/sign-in/" + field), ("POST", "auth/device/code"), ("GET", "auth/device"),
                ("POST", "auth/device/approve"), ("POST", "auth/device/token"), ("POST", "auth/sign-out")])
            for method, path, headers, _ in mock_server.AUTH["log"]:
                self.assertNotIn("Authorization", headers, path)
                if "Cookie" in headers:
                    self.assertEqual(headers["Origin"], self.base, path)
            for path, headers in ((p, h) for _, p, h, _ in mock_server.AUTH["log"] if p.endswith(("code", "token"))):
                self.assertRegex(headers["User-Agent"], r"^sermo-cli/0\.1 \(\w+/\w+; .+\)$", path)
            self.assertEqual(mock_server.AUTH["sessions"], {})
            self.assertEqual(self.saved(), {"token": "device-token-1"})
            self.assertEqual(stat.S_IMODE(os.stat(self.config).st_mode), 0o600)
            self.expect(["whoami"], ["tester"])
            self.expect(["logout"], ["Sesión cerrada"])

    def test_password_login_refusals(self):
        wrong = "Usuario o contraseña incorrectos"
        cases = (("tester", "nope", wrong), ("nadie", PASSWORD, wrong), ("a@b.test", PASSWORD, wrong),
                 ("tester", PASSWORD.strip(), wrong), ("banned", "x", "bloqueada"),
                 ("unconfirmed", "x", "confirmar el correo"), ("guessed", "x", "Demasiados intentos"),
                 ("burst", "x", "Demasiados intentos"), ("robot", "x", "sermo login --web"),
                 ("down", "x", "sermo login --web"))
        for name, password, message in cases:
            code, out, err = self.sign_in(name, password)
            self.assertEqual((code, out), (1, ""), name)
            self.assertIn(message, err, name)
            self.assertNotIn(PASSWORD.strip(), err)
            self.assertEqual(self.saved(), {}, name)

    def test_password_login_needs_both_and_takes_no_cut_password(self):
        for stdin in ("", "\n", "tester\n", "tester\n\n", "\nx\n", "tester\n" + "x" * 600 + "\n"):
            code, out, err = self.run_cli("login", stdin=stdin)
            self.assertEqual((code, out), (1, ""), stdin[:20])
            self.assertTrue(err)
            self.assertEqual(mock_server.AUTH["log"], [], stdin[:20])

    def test_password_is_not_sent_in_cleartext_to_a_remote_host(self):
        self.env["SERMO_BASE_URL"] = "http://192.0.2.1:9"
        code, out, err = self.sign_in()
        self.assertEqual((code, out), (1, ""))
        self.assertIn("No se envía la contraseña por http:// sin cifrar; usa https://", err)

    def test_failure_after_sign_in_closes_the_session_and_saves_nothing(self):
        for step in ("code", "claim", "approve", "token", "me"):
            mock_server.reset_auth()
            mock_server.AUTH["fail"] = step
            code, out, err = self.sign_in()
            self.assertEqual((code, out), (1, ""), step)
            self.assertIn("Error del servidor (500)", err, step)
            self.assertEqual(self.requests()[-1] if step != "me" else self.requests()[-2],
                             ("POST", "auth/sign-out"), step)
            self.assertEqual((mock_server.AUTH["sessions"], mock_server.AUTH["tokens"]), ({}, set()), step)
            self.assertEqual(self.saved(), {}, step)

    def test_device_login_wins_over_the_api_key_and_keeps_it(self):
        self.login()
        self.assertEqual(self.sign_in(), (0, SIGNED_IN, ""))
        self.assertEqual(self.saved(), {"api_key": "good-key", "token": "device-token-1"})
        self.assertEqual(self.sign_in(), (0, SIGNED_IN, ""))
        self.assertEqual(mock_server.AUTH["tokens"], {"device-token-2"})  # the old one was ended
        mock_server.AUTH["tokens"].clear()
        self.assertEqual(self.run_cli("whoami"), (1, "", ENDED + "Ejecuta: sermo login\n"))
        self.assertEqual(self.run_cli("forums"), (1, "", ENDED + "Ejecuta: sermo login\n"))

    def test_key_login_drops_the_device_login(self):
        self.assertEqual(self.sign_in(), (0, SIGNED_IN, ""))
        self.login()
        self.assertEqual(self.saved(), {"api_key": "good-key"})
        self.assertEqual(mock_server.AUTH["tokens"], set())

    def test_logout_with_a_key_and_a_device_login_keeps_the_key(self):
        self.login()
        self.assertEqual(self.sign_in(), (0, SIGNED_IN, ""))
        self.expect(["logout"], ["Sesión cerrada. La clave API guardada se mantiene"])
        self.assertEqual(self.saved(), {"api_key": "good-key"})
        self.assertEqual(mock_server.AUTH["tokens"], set())
        self.expect(["logout"], ["Sesión cerrada"])
        self.assertEqual(self.saved(), {})

    def test_logout_of_an_ended_login_and_without_network(self):
        self.save("token=ended\n")
        self.expect(["logout"], ["Sesión cerrada"])
        self.assertEqual(self.saved(), {})
        self.env["SERMO_BASE_URL"] = "http://127.0.0.1:1"
        self.save("token=device-token-9\n")
        self.expect(["logout"], ["Sesión cerrada aquí, pero no se pudo avisar al foro: puede seguir abierta allí"])
        self.assertEqual(self.saved(), {})

    def test_web_login_shows_the_code_and_polls(self):
        mock_server.AUTH["web"] = ["authorization_pending", "slow_down", "approve"]
        began = time.monotonic()
        code, out, err = self.run_cli("login", "--web")
        self.assertGreaterEqual(time.monotonic() - began, 8)  # 1 s, 1 s, then 5 s more
        self.assertEqual((code, err), (0, ""))
        for text in (self.base + "/device?user_code=ABCD2345", self.base + "/device ", "ABCD2345", SIGNED_IN):
            self.assertIn(text, out)
        self.assertEqual(self.requests(), [("POST", "auth/device/code")] + [("POST", "auth/device/token")] * 3)
        self.assertEqual(self.saved(), {"token": "device-token-1"})

    def test_web_login_denied_or_expired(self):
        for answer, message in (("access_denied", "denegado"), ("expired_token", "sermo login --web")):
            mock_server.AUTH["web"] = [answer]
            code, _, err = self.run_cli("login", "--web")
            self.assertEqual(code, 1, answer)
            self.assertIn(message, err)
            self.assertEqual(self.saved(), {})

    def test_web_login_can_be_left_with_ctrl_c(self):
        with subprocess.Popen([os.path.join(BUILD, "sermo"), "login", "--web"], env=self.env,
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE) as proc:
            out = b""
            while b"Ctrl+C" not in out:
                self.assertTrue(select.select([proc.stdout], [], [], 10)[0], out)
                out += os.read(proc.stdout.fileno(), 4096)
            proc.send_signal(signal.SIGINT)
            self.assertEqual(proc.wait(10), -signal.SIGINT)
        self.assertEqual(self.saved(), {})

    def test_base_url_without_scheme_is_rejected(self):
        os.makedirs(os.path.dirname(self.config))
        with open(self.config, "w", encoding="utf-8") as out:
            out.write("api_key=good-key\nbase_url=key.invalid\n")
        del self.env["SERMO_BASE_URL"]
        code, out, err = self.run_cli("whoami")
        self.assertEqual((code, out), (1, ""))
        self.assertIn("URL no admitida", err)
        self.assertNotIn("good-key", err)

    def test_private_commands_without_key(self):
        for args in (["whoami"], ["alerts"], ["chats"], ["chat", "3"]):
            code, out, err = self.run_cli(*args)
            self.assertEqual((code, out), (1, ""), args)
            self.assertIn("sermo login", err)

    def test_revoked_key(self):
        self.save("api_key=revoked\n")
        self.assertEqual(self.run_cli("whoami"), (1, "", EXPIRED))
        self.assertEqual(self.run_cli("forums"), (1, "", EXPIRED))

    def test_forums_and_threads(self):
        self.expect(["forums"], ["43\tcategory\t0\tComunidad\t0", "44\tforum\t1\tForo Libre\t7"])
        self.expect(["threads", "44", "--page", "1", "--limit", "5"],
                    ["9\t2\t1\tFijo\talice\t2025-05-06 07:08", f"10\t2\t0\tNormal  [31m\talice\t{WHEN}",
                     "11\t2\t0\tAnon\tInvitado\t2025-08-09 10:11"])

    def test_thread(self):
        self.expect(["thread", "10"], ["#10 Normal (página 1 de 1)", f"--- 100 #0 alice {WHEN}", "Hola mundo"])
        self.expect(["thread", "10", "--limit", "2", "--page", "2"],
                    ["#10 Normal (página 2 de 2)", f"--- 100 #0 alice {WHEN}", "Hola mundo"])

    def test_thread_pages_follow_positions_not_reply_count(self):
        self.expect(["thread", "16"], ["#16 Huecos (página 1 de 2)", f"--- 1600 #0 alice {WHEN}", "primero"])
        self.expect(["thread", "16", "--page", "2"],
                    ["#16 Huecos (página 2 de 2)", f"--- 1624 #24 alice {WHEN}", "ultimo"])

    def test_body_cannot_forge_a_post_header(self):
        self.expect(["thread", "13"], ["#13 Falsa (página 1 de 1)", f"--- 300 #0 alice {WHEN}",
                                       " --- 99 #5 admin 2027-01-01 10:00", " --- #5 admin 2027-01-01 10:00"])

    def test_key_is_never_sent_in_cleartext_to_a_remote_host(self):
        # 0.0.0.0 reaches this machine but is not a loopback address, so a leak would show up here.
        with socket.create_server(("0.0.0.0", 0)) as listener:
            for host in ("0.0.0.0", "192.0.2.1"):
                self.env["SERMO_BASE_URL"] = f"http://{host}:{listener.getsockname()[1]}"
                self.save("api_key=good-key\n")
                code, out, err = self.run_cli("whoami")
                self.assertEqual((code, out), (1, ""), host)
                self.assertIn("No se envía la clave por http:// sin cifrar; usa https://", err)
                self.assertNotIn("good-key", err)
            self.assertEqual(select.select([listener], [], [], 0.2)[0], [])

    def test_search(self):
        self.expect(["search", "hola mundo"], ["10\t100\tNormal\tHola mundo"])

    def test_alerts_chats_chat(self):
        self.login()
        self.expect(["alerts"], ["5\t0\treply\tNormal\t/hilos/10", "4\t1\treaction\t\t/x"])
        self.expect(["chats"], ["3\t1\tCharla\tque bola", "2\t0\tVieja\t"])
        self.expect(["chat", "3"], ["#3 Charla (página 1 de 3)", f"--- 31 alice {WHEN}", "que bola"])

    def test_api_error_message(self):
        code, out, err = self.run_cli("thread", "999")
        self.assertEqual((code, out), (1, ""))
        self.assertIn("No encontrado", err)

    def write(self, args, stdin="", code=0):
        del mock_server.WRITES[:]
        got, out, err = self.run_cli(*args, stdin=stdin)
        self.assertEqual(got, code, (args, out, err))
        return out, err

    def test_write_commands(self):
        self.login()
        body = 'dice "a\\b"\n\tñ 🎉 \x01\x1b fin'
        url = self.base + "/threads/"
        cases = (
            (["new-thread", "44", 'Un "título"'], f"77\t{url}77\n", "POST", "/api/v1/nodes/44/threads",
             {"title": 'Un "título"', "body": body}),
            (["reply", "10"], "101\n", "POST", "/api/v1/threads/10/posts", {"body": body}),
            (["edit", "140"], "140\n", "PATCH", "/api/v1/posts/140", {"body": body}),
            (["send", "3"], "32\n", "POST", "/api/v1/conversations/3/messages", {"body": body}),
            (["new-chat", "BOB", "Hola"], "8\n", "POST", "/api/v1/conversations",
             {"title": "Hola", "recipientIds": [5], "body": body}),
            (["delete-post", "141"], "141\n", "DELETE", "/api/v1/posts/141", None),
            (["delete-thread", "14"], f"14\t{url}14\n", "DELETE", "/api/v1/threads/14", None),
            (["edit-message", "31"], "31\n", "PATCH", "/api/v1/conversation-messages/31", {"body": body}),
            (["delete-message", "31"], "31\n", "DELETE", "/api/v1/conversation-messages/31", None),
        )
        for args, out, method, path, sent in cases:
            self.assertEqual(self.write(args, body + "\n"), (out, ""), args)
            self.assertEqual(mock_server.WRITES, [(method, path, sent)], args)

    def test_new_chat_matches_accented_username_case_insensitively(self):
        self.login()
        self.assertEqual(self.write(["new-chat", "ángel", "Hola"], "hola\n"), ("8\n", ""))
        self.assertEqual(mock_server.WRITES, [("POST", "/api/v1/conversations",
                                               {"title": "Hola", "recipientIds": [9], "body": "hola"})])

    def test_write_refusals_show_the_server_message_and_are_not_retried(self):
        self.login()
        for thread_id, message in (("403", "El hilo está cerrado"), ("429", "Espera un poco")):
            out, err = self.write(["reply", thread_id], "hola", 1)
            self.assertEqual((out, err), ("", f"Error del servidor ({thread_id}): {message}\n"))
            self.assertEqual(len(mock_server.WRITES), 1)
        self.assertEqual(self.write(["reply", "401"], "hola", 1), ("", EXPIRED))

    def test_edit_message_refusals(self):
        self.login()
        self.assertEqual(self.write(["edit-message", "403"], "hola", 1),
                         ("", "Error del servidor (403): Sin permiso\n"))
        self.assertEqual(len(mock_server.WRITES), 1)
        self.assertEqual(self.write(["edit-message", "401"], "hola", 1), ("", EXPIRED))
        self.assertEqual(self.write(["edit-message", "31"], " \n", 1)[0], "")
        self.assertEqual(mock_server.WRITES, [])

    def test_bad_input_is_refused_before_any_request(self):
        self.login()
        long_body, long_title = "a" * 10001, "t" * 151
        cases = ((["reply", "10"], ""), (["reply", "10"], " \n\t\n"), (["reply", "10"], long_body),
                 (["reply", "10"], "🎉" * 5001), (["reply", "10"], "a\0b"), (["reply", "10"], "a\udcff"),
                 (["edit", "140"], ""), (["send", "3"], long_body), (["new-thread", "44", long_title], "x"),
                 (["new-thread", "44", "  "], "x"), (["new-chat", "bob", long_title], "x"),
                 (["new-chat", "bo", "t"], "x"))
        for args, text in cases:
            del mock_server.WRITES[:]
            done = subprocess.run([os.path.join(BUILD, "sermo"), *args], env=self.env, capture_output=True,
                                  input=text.encode("utf-8", "surrogateescape"), timeout=30)
            self.assertEqual((done.returncode, done.stdout), (1, b""), (args, text[:20]))
            self.assertTrue(done.stderr, args)
            self.assertEqual(mock_server.WRITES, [], args)
        self.assertEqual(self.write(["reply", "10"], "a" * 10000 + "\n")[0], "101\n")

    def test_writing_needs_a_key(self):
        for args in (["reply", "10"], ["delete-post", "141"], ["new-chat", "bob", "t"]):
            out, err = self.write(args, "hola", 1)
            self.assertEqual(out, "")
            self.assertIn("sermo login", err)
            self.assertEqual(mock_server.WRITES, [])

    def test_usage(self):
        bad = (["nope"], ["threads"], ["threads", "x"], ["threads", "1/../2"], ["thread", "10", "--page"],
               ["thread", "10", "--page", "0"], ["thread", "10", "--limit", "101"], ["search"],
               ["login", "key"], ["login", "--web", "x"], ["login", "--nope"], ["logout", "--web"], ["forums", "extra"],
               ["new-thread", "44"], ["new-thread", "x", "t"], ["reply"], ["send", "3", "text"],
               ["new-chat", "bob"], ["delete-post", "0"])
        for args in bad:
            code, out, err = self.run_cli(*args)
            self.assertEqual((code, out), (2, ""), args)
            self.assertIn("sermo", err)

    def test_tui_needs_a_terminal(self):
        for args in ([], ["tui"]):
            self.assertEqual(self.run_cli(*args), (1, "", "La interfaz necesita un terminal\n"))


UP, DOWN, ESC = b"\x1b[A", b"\x1b[B", b"\x1b"
# Every escape sequence the TUI itself may write; anything else came from the server.
OWN_ESCAPES = re.compile(rb"\x1b\[(\?1049[hl]|\?25[hl]|\d+;\d+H|2K|2J|0m|0;7m|[01];3[0-7];4[0-7]m)")
STYLE = re.compile(rb"\x1b\[[0-9;]*m")
BAR = "\x1b[0;30;46m"  # the selected row or header
MARK = "\x1b[1;33;40m* \x1b[1;37;40m"
BAR_MARK = BAR + "* " + BAR


def plain(output):
    """The output without styles, to look for text that is drawn in several colours."""
    return STYLE.sub(b"", output)


def char_cols(char):
    if unicodedata.combining(char) or char in "\u200d\ufe0f":
        return 0
    return 2 if unicodedata.east_asian_width(char) in "WF" else 1


class Grid:
    """What a terminal of that size shows after the output; broken lists the writes that do not fit."""

    def __init__(self, output, rows, cols, widens=True):
        self.widens = widens  # whether U+FE0F makes the symbol before it two columns wide, as in tmux 3.6
        self.cells = [[" "] * cols for _ in range(rows)]
        self.rows, self.cols, self.row, self.col = rows, cols, 0, 0
        self.broken = []
        for part in re.split(r"(\x1b\[[?0-9;]*[A-Za-z])", output.decode(errors="ignore")):
            if part.startswith("\x1b"):
                self.control(part)
            else:
                for char in part:
                    self.write(char)
        self.lines = ["".join(row) for row in self.cells]

    def control(self, escape):
        if escape.endswith("H"):
            self.row, self.col = (int(n) - 1 for n in escape[2:-1].split(";"))
            if self.row >= self.rows or self.col >= self.cols:
                self.broken.append(("moved outside", self.row, self.col))
        elif escape == "\x1b[2K":
            self.cells[self.row] = [" "] * self.cols
        elif escape == "\x1b[2J":
            self.cells = [[" "] * self.cols for _ in range(self.rows)]

    def write(self, char):
        if char == "\ufe0f" and self.widens and self.col and char_cols(self.cells[self.row][self.col - 1] or "漢") == 1:
            char, cols = "", 1  # the second half of the symbol
        else:
            cols = char_cols(char)
            if not cols:
                return
        if self.row >= self.rows or self.col + cols > self.cols:
            self.broken.append(("outside", self.row, self.col, char))
            return
        if self.cells[self.row][self.col] != " ":
            self.broken.append(("overwritten", self.row, self.col, char))
        self.cells[self.row][self.col:self.col + cols] = [char] + [""] * (cols - 1)
        self.col += cols


class Terminal(unittest.TestCase):
    """A client running on a pseudo-terminal."""

    def start(self, key=None, command="tui", editor=None, no_color="", refresh_ms="", token=None, extra=None):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        mock_server.reset_auth()
        self.config = os.path.join(tmp.name, "sermo", "config")
        if key or token:
            os.mkdir(os.path.join(tmp.name, "sermo"))
            with open(self.config, "w", encoding="utf-8") as out:
                out.write(owned(f"api_key={key}" if key else f"token={token}", Cli.base))
        env = dict(os.environ, XDG_CONFIG_HOME=tmp.name, SERMO_BASE_URL=Cli.base, LC_ALL="C")
        self.tmp = tmp.name
        self.reply = os.path.join(tmp.name, "reply")
        self.seen = os.path.join(tmp.name, "seen")
        if editor is None:
            editor = os.path.join(tmp.name, "editor")
            with open(editor, "w", encoding="utf-8") as out:
                out.write(FAKE_EDITOR)
            os.chmod(editor, 0o700)
        env.update(EDITOR=editor, TMPDIR=tmp.name, FAKE_REPLY=self.reply, FAKE_SEEN=self.seen)
        env.pop("VISUAL", None)
        env["NO_COLOR"] = no_color
        env["SERMO_REFRESH_MS"] = refresh_ms
        env.update(extra or {})
        del mock_server.WRITES[:]
        del mock_server.READS[:]
        self.master, self.slave = pty.openpty()
        self.addCleanup(os.close, self.master)
        self.addCleanup(os.close, self.slave)
        self.resize(24, 80)
        self.tty = self.settings()
        self.output = b""
        self.proc = subprocess.Popen([os.path.join(BUILD, "sermo"), *command.split()], env=env, stdin=self.slave,
                                     stdout=self.slave, stderr=self.slave, start_new_session=True)
        self.addCleanup(self.proc.wait)
        self.addCleanup(self.proc.kill)

    def resize(self, rows, cols):
        fcntl.ioctl(self.slave, termios.TIOCSWINSZ, struct.pack("HHHH", rows, cols, 0, 0))

    def settings(self):
        """The terminal's, without the mark that the kernel of NetBSD sets when a program leaves raw mode."""
        found = termios.tcgetattr(self.slave)
        found[3] &= ~termios.PENDIN
        return found

    def read(self):
        if select.select([self.master], [], [], 0.05)[0]:
            self.output += os.read(self.master, 65536)
            return True
        return False

    def see(self, *texts, since=0, wait=10):
        deadline = time.monotonic() + wait
        while not all(t.encode() in self.output[since:] or t.encode() in plain(self.output[since:]) for t in texts):
            if time.monotonic() > deadline:
                self.fail(f"{texts} not in {self.output[since:][-2000:]!r}")
            self.read()

    def drain(self):
        while self.read():  # some systems hand over a screen in pieces
            pass

    def press(self, keys, *texts):
        self.drain()  # what is left of the last screen is not the answer
        mark = len(self.output)
        os.write(self.master, keys)
        self.see(*texts, since=mark)
        return mark

    def finish(self, code=0):
        deadline = time.monotonic() + 10
        while self.proc.poll() is None and time.monotonic() < deadline:
            self.read()
        while self.read():
            pass
        self.assertEqual(self.proc.poll(), code)
        self.assertIn(b"\x1b[?25h\x1b[?1049l", self.output)
        self.assertEqual(self.settings(), self.tty)
        rest = OWN_ESCAPES.sub(b"", self.output)
        for bad in (b"\x1b", b"\x07", b"\xc2\x9b"):
            self.assertNotIn(bad, rest)

    def will_write(self, text):
        with open(self.reply, "w", encoding="utf-8") as out:
            out.write(text)

    def edited(self):
        """What the editor was given: [path, mode, content]."""
        with open(self.seen, encoding="utf-8") as src:
            return json.load(src)

    def drafts(self):
        return [name for name in os.listdir(self.tmp) if name.startswith("sermo-")]

    def open_two_posts(self):
        self.start("good-key")
        self.see("Foro Libre")
        self.press(b"/dos\r", "Dos")
        self.press(b"\r", BAR + "─ #0 alice", "responde")

    def quit(self, keys=b"qqq"):
        os.write(self.master, keys)
        self.finish()

class Tui(Terminal):
    def test_browse_forum_thread_and_pages(self):
        self.start()
        self.see("Comunidad", "Foro Libre", "7 hilos")
        self.press(b"\r", "[Fijo] Fijo", "Normal  [31m", "página 1 de 2")
        self.press(b">", "Larga", "página 2 de 2")
        self.press(b"\r", "primera", "parte", "página 1 de 3")
        self.press(b">", "segunda parte", "página 2 de 3")
        self.press(b"<", "primera", "página 1 de 3")
        self.press(b"r", "primera")
        self.press(b"b", "Larga", "página 2 de 2")
        self.press(b"<", "[Fijo] Fijo", "página 1 de 2")
        self.press(b"j" + DOWN + UP, "Normal")
        self.press(b"\r", "Hola mundo")
        self.press(ESC, "[Fijo] Fijo")
        self.press(b"j\r", "Error del servidor (404): No encontrado")
        self.press(b"q", "[Fijo] Fijo")
        self.press(b"q", "Foro Libre", "7 hilos")
        os.write(self.master, b"q")
        self.finish()

    def test_body_cannot_forge_a_post_header(self):
        self.start()
        self.see("Foro Libre")
        self.press(b"/", "Buscar: ")
        self.press(b"falsa\r", "Falsa")
        self.press(b"\r", "#0 alice", "│  --- 99 #5 admin", "│  --- #5 admin")
        os.write(self.master, b"qqq")
        self.finish()

    def test_search_help_and_resize(self):
        self.start()
        self.see("Foro Libre")
        self.press(b"?", "AvPág, RePág")
        self.press(b"?", "Comando")
        self.press(b"/", "Buscar: ")
        self.press(b"hola mundoX\x7f", "Buscar: hola mundo")
        self.press(b"\r", "Normal: Hola mundo")
        self.press(b"\r", "#0 alice")
        self.press(b"b", "Normal: Hola mundo")
        self.press(b"b", "Foro Libre")
        mark = len(self.output)
        self.resize(10, 10)
        self.proc.send_signal(signal.SIGWINCH)
        self.see("Foro Lib", since=mark)
        self.assertNotIn(b"Foro Libre", self.output[mark:])
        os.write(self.master, b"q")
        self.finish()

    def test_reply_quote_and_edit(self):
        self.open_two_posts()
        self.will_write("mi respuesta\n")
        self.press(b"c", "¿Enviar? s/n")
        path, mode, content = self.edited()
        self.assertEqual((os.path.dirname(path), mode, content), (self.tmp, 0o600, ""))
        self.press(b"s", "Enviado", "abre")
        self.assertEqual(mock_server.WRITES, [("POST", "/api/v1/threads/14/posts", {"body": "mi respuesta"})])
        self.assertEqual(self.drafts(), [])

        del mock_server.WRITES[:]
        self.will_write("cito\n")
        self.press(b"pn", BAR + "─ #1 alice")
        self.press(b"R", "¿Enviar? s/n")
        self.assertEqual(self.edited()[2],
                         '[QUOTE="alice, post: 141, member: 1"]responde[31m\nfin[/QUOTE]\n\n')
        self.press(b"s", "Enviado")

        del mock_server.WRITES[:]
        self.will_write("nuevo texto")
        self.press(b"p", BAR + "─ #0 alice")
        self.press(b"e", "¿Enviar? s/n")
        self.assertEqual(self.edited()[2], "abre [b]hilo[/b]\n")
        self.press(b"s", "Enviado")
        self.assertEqual(mock_server.WRITES, [("PATCH", "/api/v1/posts/140", {"body": "nuevo texto"})])
        self.quit()

    def test_unchanged_text_cancels_and_declined_draft_is_kept(self):
        self.open_two_posts()
        self.press(b"c", "Cancelado")
        self.press(b"e", "Cancelado")
        self.will_write("  \n")
        self.press(b"c", "Cancelado")
        self.assertEqual(self.drafts(), [])
        self.will_write("no lo mandes")
        self.press(b"c", "¿Enviar? s/n")
        self.press(b"n", "No enviado", "sermo-")
        with open(os.path.join(self.tmp, self.drafts()[0]), encoding="utf-8") as src:
            self.assertEqual(src.read(), "no lo mandes")
        self.assertEqual(mock_server.WRITES, [])
        self.quit()

    def test_failed_send_keeps_the_draft(self):
        self.start("good-key")
        self.see("Foro Libre")
        self.press(b"\r", "Normal")
        self.will_write("cuerpo")
        self.press(b"c", "Título: ")
        self.press(b"x" * 151 + b"\r", "demasiado largo")
        self.press(b"c", "Título: ")
        self.press(b"Nuevo\r", "¿Enviar? s/n")
        self.press(b"s", "Enviado")
        self.assertEqual(mock_server.WRITES,
                         [("POST", "/api/v1/nodes/44/threads", {"title": "Nuevo", "body": "cuerpo"})])
        mock_server.ANSWERS["POST", "/api/v1/nodes/44/threads"] = (403, {"error": {"message": "Sin permiso"}})
        self.addCleanup(mock_server.ANSWERS.__setitem__, ("POST", "/api/v1/nodes/44/threads"),
                        (201, {"thread": {"id": 77}}))
        self.press(b"c", "Título: ")
        self.press(b"Otro\r", "¿Enviar? s/n")
        self.press(b"s", "Sin permiso", "sermo-")
        self.assertEqual(len(self.drafts()), 1)
        self.quit(b"qq")

    def test_delete_post_and_thread(self):
        self.open_two_posts()
        self.press(b"n", BAR + "─ #1 alice")
        self.press(b"d", "#1 de alice", "? s/n")
        self.press(b"n", "Cancelado")
        self.assertEqual(mock_server.WRITES, [])
        self.press(b"d", "s/n")
        self.press(b"s", "Borrado")
        self.press(b"p", BAR + "─ #0 alice")
        self.press(b"d", "hilo entero")
        self.press(b"s", "Borrado", "Dos: x")
        self.assertEqual(mock_server.WRITES, [("DELETE", "/api/v1/posts/141", None),
                                              ("DELETE", "/api/v1/threads/14", None)])
        self.quit(b"qq")

    def test_conversations(self):
        self.start("good-key")
        self.see("Foro Libre")
        self.press(UP + UP + b"\r", "Charla")
        self.will_write("buenas")
        self.press(b"c", "Destinatario: ")
        self.press(b"nadie\r", "No existe el usuario nadie")
        self.press(b"c", "Destinatario: ")
        self.press(b"Bob\r", "Título: ")
        self.press(b"Saludo\r", "¿Enviar? s/n")
        self.press(b"s", "Enviado")
        self.press(b"\r", BAR + "─ alice")
        self.press(b"c", "¿Enviar? s/n")
        self.press(b"s", "Enviado")
        self.press(b"d", "mensaje de alice", "(\xabque bola\xbb)? s/n")
        self.press(b"s", "Borrado")
        self.assertEqual(mock_server.WRITES, [
            ("POST", "/api/v1/conversations", {"title": "Saludo", "recipientIds": [5], "body": "buenas"}),
            ("POST", "/api/v1/conversations/3/messages", {"body": "buenas"}),
            ("DELETE", "/api/v1/conversation-messages/31", None)])
        self.quit()

    def test_ctrl_c_in_the_editor_does_not_kill_the_client(self):
        self.start("good-key", editor="trap : INT; kill -INT 0; true")
        self.see("Foro Libre")
        self.press(b"/dos\r", "Dos")
        self.press(b"\r", "responde")
        self.press(b"c", "Cancelado")
        self.quit()

    def test_editor_that_cannot_run(self):
        self.start("good-key", editor="/nonexistent")
        self.see("Foro Libre")
        self.press(b"/dos\r", "Dos")
        self.press(b"\r", "responde")
        self.press(b"c", "El editor falló")
        self.assertEqual(self.drafts(), [])
        self.quit()

    def test_writing_without_a_key(self):
        self.start()
        self.see("Foro Libre")
        self.press(b"\r", "Normal")
        self.press(b"c", "Se necesita iniciar sesión. Pulsa i para entrar")
        self.quit(b"qq")

    def test_private_screens(self):
        self.start("good-key")
        self.see("Foro Libre")
        self.press(UP + UP + UP + b"\r", "reply      Normal", "/hilos/10")
        self.press(b"b", "Foro Libre")
        self.press(DOWN + b"\r", "Charla — que bola", "Vieja")
        self.press(b"\r", "que bola", "página 1 de 3")
        self.press(b">", "mensaje nuevo", "página 2 de 3")
        self.press(b"b", "Vieja")
        self.press(b"b", "Foro Libre")
        os.write(self.master, b"q")
        self.finish()

    def test_private_screens_without_key(self):
        self.start()
        self.see("Foro Libre")
        self.press(UP + UP + UP + b"\r", "Se necesita iniciar sesión. Pulsa i para entrar")
        self.press(b"b" + DOWN + b"\r", "Se necesita iniciar sesión. Pulsa i para entrar")
        os.write(self.master, b"qq")
        self.finish()

    def test_revoked_key(self):
        self.start("revoked")
        self.see("Clave API inválida o revocada. Pulsa i para entrar")
        os.write(self.master, b"q")
        self.finish()

    def test_signals_at_the_key_prompt_restore_echo(self):
        for number in (signal.SIGINT, signal.SIGTERM):
            self.start(command="login --key")
            deadline = time.monotonic() + 10
            while termios.tcgetattr(self.slave)[3] & termios.ECHO and time.monotonic() < deadline:
                self.read()
            self.see("Clave API: ")
            self.proc.send_signal(number)
            self.assertEqual(self.proc.wait(10), -number)
            self.assertEqual(self.settings(), self.tty)

    def test_signals_restore_the_terminal(self):
        for number in (signal.SIGINT, signal.SIGTERM):
            self.start()
            self.see("Foro Libre")
            self.proc.send_signal(number)
            self.finish(-number)


class SignIn(Terminal):
    """Signing in from a terminal and from inside the interface."""

    def assert_kept_secret(self):
        self.assertNotIn(PASSWORD.strip().encode(), self.output)
        with open(self.config, encoding="utf-8") as src:
            text = src.read()
        self.assertEqual(text, owned("token=device-token-1", Cli.base))

    def type_password(self, password=PASSWORD):
        mark = self.press(b"i", "Usuario o correo: ")
        self.press(b"tester\r", "Contraseña: ")
        self.press(password.encode(), "*" * len(password))
        return mark

    def test_terminal_login_hides_the_password(self):
        self.start(command="login")
        self.see("Usuario o correo: ")
        self.press(b"tester\n", "Contraseña: ")
        self.assertFalse(termios.tcgetattr(self.slave)[3] & termios.ECHO)
        self.press(PASSWORD.encode() + b"\n", "Sesión iniciada como tester")
        self.assertEqual(self.proc.wait(10), 0)
        self.assertEqual(self.settings(), self.tty)
        self.assert_kept_secret()

    def test_signals_at_the_password_prompt_restore_echo(self):
        self.start(command="login")
        self.see("Usuario o correo: ")
        self.press(b"tester\n", "Contraseña: ")
        self.proc.send_signal(signal.SIGINT)
        self.assertEqual(self.proc.wait(10), -signal.SIGINT)
        self.assertEqual(self.settings(), self.tty)

    def test_guest_signs_in_from_the_forum_list(self):
        self.start()
        self.see("Foro Libre", "[?]Ayuda [i]Entrar [Enter]Abrir")
        self.type_password()
        self.press(b"\r", "Sesión iniciada como tester")
        self.assertIn("/api/v1/nodes/unread", mock_server.READS)
        self.assertNotIn(b"[i]Entrar", self.output[self.output.rindex("Sesión iniciada".encode()):])
        self.press(UP * 3 + b"\r", "reply      Normal")
        self.assert_kept_secret()
        self.quit(b"qq")

    def test_guest_signs_in_from_a_thread_and_stays_there(self):
        self.start()
        self.see("Foro Libre")
        self.press(b"/dos\r", "Dos: x")
        self.press(b"\r", "responde")
        self.type_password()
        self.press(b"\r", "Sesión iniciada como tester", "[c]Resp", "responde")
        self.will_write("hola")
        self.press(b"c", "¿Enviar? s/n")
        self.press(b"s", "Enviado")
        self.assertEqual(mock_server.WRITES[0][0], "POST")
        self.press(b"b", "Dos: x")
        self.quit(b"qq")

    def test_a_screen_that_asked_for_the_login_reloads(self):
        self.start()
        self.see("Foro Libre")
        self.press(UP * 3 + b"\r", "Pulsa i para entrar")
        self.type_password()
        self.press(b"\r", "reply      Normal", "Sesión iniciada como tester")
        self.press(b"b", "Foro Libre")
        self.quit(b"q")

    def test_escape_cancels_and_a_failure_keeps_the_guest_reading(self):
        self.start()
        self.see("Foro Libre")
        self.press(b"i", "Usuario o correo: ")
        self.press(ESC, "Comando")
        self.press(b"i", "Usuario o correo: ")
        self.press(b"tester\r", "Contraseña: ")
        self.press(b"abc", "***")
        self.press(ESC, "Comando")
        self.assertEqual(mock_server.AUTH["log"], [])
        self.type_password("mala")
        self.press(b"\r", "Usuario o contraseña incorrectos", "[i]Entrar")
        self.press(b"\r", "Normal")
        self.assertFalse(os.path.exists(self.config))
        self.quit(b"qq")

    def test_ended_login_can_sign_in_again(self):
        self.start(token="ended")
        self.see(ENDED + "Pulsa i para entrar")
        self.type_password()
        self.press(b"\r", "Sesión iniciada como tester", "Foro Libre")
        self.assert_kept_secret()
        self.quit(b"q")

    def test_password_takes_accents_and_is_masked_per_character(self):
        self.start()
        self.see("Foro Libre")
        self.press(b"i", "Usuario o correo: ")
        self.press(b"tester\r", "Contraseña: ")
        mark = self.press("øü€".encode(), "***")
        self.press(b"\x7f", "**")
        self.assertNotIn(b"****", self.output[mark:])
        self.assertNotIn("ø".encode(), self.output[mark:])
        self.press(ESC, "Comando")
        self.quit(b"q")


ON_RECENT = UP * 4 + b"\r"  # from the first forum up to [Recientes]
ON_ALERTS = UP * 3 + b"\r"


class Credentials(unittest.TestCase):
    """A credential goes only to its server, and a signal does not leave a login half done."""

    setUp, run_cli, login, sign_in, expect = Cli.setUp, Cli.run_cli, Cli.login, Cli.sign_in, Cli.expect
    saved, raw_saved, write_config = Cli.saved, Cli.raw_saved, Cli.write_config
    base = property(lambda self: Cli.base)

    def other_server(self):
        """A second forum; returns its address and what it is sent."""
        seen = []

        class Other(mock_server.Handler):
            def parse_request(self):
                ok = super().parse_request()
                if ok:
                    seen.append((self.path, self.headers["Authorization"], self.headers["Cookie"]))
                return ok

        server = mock_server.ThreadingHTTPServer(("127.0.0.1", 0), Other)
        server.daemon_threads = True
        threading.Thread(target=server.serve_forever, daemon=True).start()
        self.addCleanup(server.server_close)
        self.addCleanup(server.shutdown)
        return f"http://127.0.0.1:{server.server_port}", seen

    def check_stays_home(self, login, name, value):
        other, seen = self.other_server()
        login()
        self.env["SERMO_BASE_URL"] = other + "/"
        code, _, err = self.run_cli("whoami")
        self.assertEqual(code, 1)
        self.assertIn("sermo login", err)
        self.assertEqual(self.run_cli("forums")[0], 0)
        self.expect(["logout"], ["Sesión cerrada"])
        self.assertTrue(seen)
        self.assertEqual({(auth, cookie) for _, auth, cookie in seen}, {(None, None)})
        self.assertEqual(self.raw_saved(), {name: value, name + "_server": self.base})
        self.env["SERMO_BASE_URL"] = self.base + "/"  # a trailing slash is the same server
        self.expect(["whoami"], ["tester"])

    def test_token_stays_with_its_server(self):
        self.check_stays_home(self.sign_in, "token", "device-token-1")
        self.assertEqual(mock_server.AUTH["tokens"], {"device-token-1"})

    def test_api_key_stays_with_its_server(self):
        self.check_stays_home(self.login, "api_key", "good-key")

    def test_login_on_another_server_sends_the_old_token_nowhere(self):
        other, seen = self.other_server()
        self.sign_in()
        self.env["SERMO_BASE_URL"] = other
        del mock_server.AUTH["log"][:]
        self.assertEqual(self.sign_in(), (0, SIGNED_IN, ""))
        self.assertNotIn("Bearer device-token-1", [auth for _, auth, _ in seen])
        self.assertNotIn("/api/v1/me/device-login/sign-out", [path for path, _, _ in seen])
        self.assertEqual(self.saved(), {"token": "device-token-2"})

    def test_key_login_on_another_server_keeps_the_token(self):
        other, _ = self.other_server()
        self.sign_in()
        self.env["SERMO_BASE_URL"] = other
        self.login()
        self.assertEqual(self.raw_saved(), {"token": "device-token-1", "token_server": self.base,
                                            "api_key": "good-key", "api_key_server": other})
        self.expect(["logout"], ["Sesión cerrada"])
        self.assertEqual(self.raw_saved(), {"token": "device-token-1", "token_server": self.base})

    def test_old_file_belongs_to_its_base_url(self):
        other, seen = self.other_server()
        for line in ("api_key=good-key", "token=device-token-7"):
            mock_server.AUTH["tokens"].add("device-token-7")
            self.write_config(f"{line}\nbase_url={self.base}/\n")
            del self.env["SERMO_BASE_URL"]
            self.expect(["whoami"], ["tester"])
            self.env["SERMO_BASE_URL"] = other
            self.assertEqual(self.run_cli("whoami")[0], 1, line)
            self.env["SERMO_BASE_URL"] = self.base
        self.assertEqual({auth for _, auth, _ in seen}, set())

    def test_old_file_owner_is_written_down_when_the_other_credential_is_saved(self):
        other, _ = self.other_server()
        self.write_config(f"token=device-token-7\nbase_url={other}\n")
        self.login()
        self.assertEqual(self.raw_saved(), {"token": "device-token-7", "token_server": other, "base_url": other,
                                            "api_key": "good-key", "api_key_server": self.base})

    def test_old_file_without_base_url_is_not_sent_elsewhere(self):
        # It belongs to the real forum, so only the silence towards the mock is checked.
        other, seen = self.other_server()
        self.env["SERMO_BASE_URL"] = other
        for line in ("api_key=good-key", "token=device-token-7"):
            self.write_config(line + "\n")
            self.assertEqual(self.run_cli("whoami")[0], 1, line)
            self.run_cli("forums")
            self.run_cli("logout")
            self.assertEqual({auth for _, auth, _ in seen}, {None}, line)
            self.assertEqual(self.raw_saved(), dict([line.split("=")]), line)

    def start_login(self, *args, stdin=""):
        proc = subprocess.Popen([os.path.join(BUILD, "sermo"), "login", *args], env=self.env, stdin=subprocess.PIPE,
                                stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        self.addCleanup(proc.communicate)
        self.addCleanup(proc.kill)
        proc.stdin.write(stdin.encode())
        proc.stdin.close()
        proc.stdin = None
        return proc

    def interrupt_at(self, step, number, *args):
        mock_server.reset_auth()
        mock_server.AUTH.update(hold=step, web=["approve"] if args else [])
        if os.path.exists(self.config):
            os.remove(self.config)
        proc = self.start_login(*args, stdin="" if args else f"tester\n{PASSWORD}\n")
        self.assertTrue(mock_server.AUTH["held"].wait(10), step)
        proc.send_signal(number)
        mock_server.AUTH["release"].set()
        proc.communicate(timeout=10)
        self.assertEqual(proc.returncode, -number, step)
        self.assertEqual(mock_server.AUTH["sessions"], {}, step)
        self.assertEqual(mock_server.AUTH["tokens"], set(self.saved().values()), step)

    def test_signal_during_a_password_login_waits_for_its_end(self):
        for step, number in (("approve", signal.SIGINT), ("me", signal.SIGINT), ("approve", signal.SIGTERM),
                             ("me", signal.SIGHUP)):
            self.interrupt_at(step, number)

    def test_signal_once_a_web_token_is_asked_for_waits_for_its_end(self):
        for step in ("token", "me"):
            self.interrupt_at(step, signal.SIGINT, "--web")

    def test_signal_while_a_key_replaces_a_token_waits_for_its_end(self):
        self.sign_in()
        mock_server.AUTH["hold"] = "end"
        proc = self.start_login("--key", stdin="good-key\n")
        self.assertTrue(mock_server.AUTH["held"].wait(10))
        proc.send_signal(signal.SIGINT)
        with self.assertRaises(subprocess.TimeoutExpired):  # the old token is not ended yet
            proc.wait(0.5)
        mock_server.AUTH["release"].set()
        proc.communicate(timeout=10)
        self.assertEqual(proc.returncode, -signal.SIGINT)
        self.assertEqual(self.saved(), {"api_key": "good-key"})
        self.assertEqual(mock_server.AUTH["tokens"], set())

    def test_address_that_does_not_fit_is_refused(self):
        # Ignoring it would use the default forum instead, and save the key without its server.
        self.env["SERMO_BASE_URL"] = self.base + "/" * (256 - len(self.base))
        for args in (("forums",), ("login", "--key")):
            self.assertEqual(self.run_cli(*args, stdin="good-key\n"), (1, "", "No se pudo leer la configuración\n"))
        self.assertFalse(os.path.exists(self.config))
        self.env["SERMO_BASE_URL"] = self.env["SERMO_BASE_URL"][:-1]
        self.login()

    def test_huge_interval_does_not_poll_in_a_loop(self):
        mock_server.AUTH["interval"] = 2 ** 32
        proc = self.start_login("--web")
        with self.assertRaises(subprocess.TimeoutExpired):
            proc.wait(1.5)
        proc.send_signal(signal.SIGINT)
        self.assertEqual(proc.wait(10), -signal.SIGINT)
        self.assertEqual([path for _, path, _, _ in mock_server.AUTH["log"]], ["/api/auth/device/code"])

    def test_huge_expires_in_still_waits_between_polls(self):
        mock_server.AUTH.update(expires_in=2 ** 63 - 1024, web=["authorization_pending", "approve"])
        began = time.monotonic()
        code, _, err = self.run_cli("login", "--web")
        self.assertEqual((code, err), (0, ""))
        self.assertGreaterEqual(time.monotonic() - began, 2)
        self.assertEqual(len([1 for _, path, _, _ in mock_server.AUTH["log"] if path.endswith("token")]), 2)


class Everyday(Terminal):
    """Task 2: opening targets, unread marks, refresh, colour and keys."""

    def fixture(self, path, value):
        self.addCleanup(mock_server.FIXTURES.__setitem__, path, mock_server.FIXTURES[path])
        mock_server.FIXTURES[path] = value

    def opened(self, key="good-key", **kwargs):
        self.start(key, **kwargs)
        self.see("Foro Libre")

    def test_guest_sees_recent_threads_without_marks_or_writes(self):
        self.opened(None)
        self.see("[Recientes]")
        mark = self.press(ON_RECENT, "Nuevo", "Normal", "Autor", "alice", "Comando")
        self.assertNotIn(b"*", self.output[mark:])
        self.press(b"u", "Se necesita iniciar sesión")
        self.press(b"\r", "#0 alice", "inicio")
        self.assertEqual(mock_server.WRITES, [])
        self.assertNotIn("/api/v1/nodes/unread", mock_server.READS)
        self.quit()

    def test_recent_threads_have_pages_and_only_threads(self):
        del mock_server.FEEDS[:]
        self.opened(None)
        mark = self.press(ON_RECENT, "Nuevo", "Normal", "página 1", "[<>]Pág", "Comando")
        self.assertNotIn(b"Ajeno", self.output[mark:])
        mark = self.press(b">", "Antiguo", "página 2", "Comando")
        loaded = self.output.index(b"Cargando...", mark)  # before it, the old page is drawn again
        self.assertNotIn(b"Nuevo", plain(self.output[loaded:]))
        del mock_server.READS[:]
        self.press(b">x<", "Nuevo", "página 1", "Comando")
        self.assertEqual(mock_server.READS, ["/api/v1/feed"])  # there is no page 3
        for asked in mock_server.FEEDS:  # naming the top forums leaves the wall posts out of the page
            self.assertEqual([part for part in asked if part.startswith("forumIds=")], ["forumIds=43"])
        self.quit(b"qq")

    def test_new_messages_are_announced_until_the_end_is_in_view(self):
        self.open_long_chat(8)
        self.press(b"\r", "página 3 de 3", "largo")
        info = mock_server.FIXTURES["/api/v1/conversations/5"]
        mark = len(self.output)
        self.fixture("/api/v1/conversations/5", dict(info, messageCount=45))
        self.see("[2 mensajes nuevos ↓]", since=mark)
        self.press(b"<", "medio", "[2 mensajes nuevos ↓]")
        self.press(b">", "previo", "[2 mensajes nuevos ↓]")
        self.assertEqual(mock_server.WRITES, [])
        mark = self.press(b"G", "final", "[?]")  # no prompt line this small, only the hints
        self.idle(1)
        self.assertNotIn("mensajes nuevos", self.output[mark:].decode(errors="ignore"))
        self.assertEqual(mock_server.WRITES[0], ("PUT", "/api/v1/conversations/5/read", {}))
        self.quit()

    def test_new_messages_are_announced_beside_a_message(self):
        path = "/api/v1/conversations/5"
        self.open_long_chat(24)
        self.press(b"\r", "página 3 de 3", "largo", "Comando")
        self.press(b"g", "1-17 de 20", "Comando")  # away from the end
        self.fixture(path, dict(mock_server.FIXTURES[path], messageCount=45))
        self.see("[2 mensajes nuevos ↓]", since=len(self.output))
        self.press(b"o", "[2 mensajes nuevos ↓]", "Este mensaje no tiene adjuntos")
        self.idle(1)
        self.assertIn("[2 mensajes nuevos ↓]", plain(self.status_line().encode()).decode())
        self.assertIn("Este mensaje no tiene adjuntos", self.status_line())
        grid = self.resized(16, 50)  # no room for both: the notice gets shorter, not the message
        self.assertIn("[2 ↓] » Este mensaje no tiene adjuntos", grid.lines[15])
        self.quit()

    def test_error_of_a_poll_goes_away_with_the_next_one(self):
        path = "/api/v1/conversations/5"
        self.open_long_chat(24)
        self.press(b"\r", "página 3 de 3", "largo", "Comando")
        chat = mock_server.FIXTURES[path]
        self.drop_fixture(path)
        self.see("Error del servidor (404)", since=len(self.output))
        mock_server.FIXTURES[path] = chat
        self.see("Comando: ", since=len(self.output))
        self.quit()

    def open_chat(self, title, shown):
        self.opened()
        self.press(UP * 2 + b"\r", title)
        self.press(b"\r", shown, "Comando")

    def test_edit_and_quote_a_conversation_message(self):
        self.open_chat("Charla", "que bola")
        self.will_write("corregido")
        self.press(b"e", "¿Enviar? s/n")
        self.assertEqual(self.edited()[2], "que [i]bola[/i]\n")
        self.press(b"s", "Enviado")
        self.will_write("respondo")
        self.press(b"R", "¿Enviar? s/n")
        self.assertEqual(self.edited()[2], '[QUOTE="alice, convMessage: 31, member: 1"]que bola[ /QUOTE] [ QUOTE]fuera'
                                           '[/QUOTE]\n\n')
        self.press(b"s", "Enviado")
        self.assertEqual(mock_server.WRITES, [
            ("PATCH", "/api/v1/conversation-messages/31", {"body": "corregido"}),
            ("POST", "/api/v1/conversations/3/messages", {"body": "respondo"})])
        self.quit()

    def test_messages_of_others_cannot_be_edited(self):
        self.fixture("/api/v1/conversations", {"items": [
            {"id": 4, "title": "Reciente", "isUnread": False, "newestMessage": None}]})
        self.open_chat("Reciente", "avisado")
        self.press(b"e", "No puedes editar ese mensaje")
        self.press(b"n", BAR + "─ alice", "Comando")
        self.press(b"e", "No puedes editar ese mensaje")
        self.assertFalse(os.path.exists(self.seen))
        self.quit()

    def test_unread_marks_first_unread_and_mark_read(self):
        self.opened()
        self.press(UP, MARK + "  Foro Libre")  # the selected row is inverted, not coloured
        self.press(DOWN, BAR_MARK + "  Foro Libre")
        self.press(ON_RECENT, BAR_MARK + "Nuevo")
        self.press(b"j", MARK + "Nuevo")
        self.press(b"k", BAR_MARK + "Nuevo")
        self.press(b"u", BAR + "─ #21 alice", "sin leer", "página 2 de 2", "Comando")
        self.assertEqual(mock_server.WRITES, [("PUT", "/api/v1/threads/15/read", {"position": 21})])
        del mock_server.READS[:]
        self.press(b"b", "Normal", "Recientes", "Comando")
        self.assertIn("/api/v1/feed", mock_server.READS)
        self.quit(b"qq")

    def test_search_result_opens_its_page_and_post(self):
        self.opened(None)
        self.press(b"/lejos\r", "Nuevo: x")
        self.press(b"\r", BAR + "─ #21 alice", "página 2 de 2")
        self.quit()

    def test_alerts_open_their_target_and_are_marked_read(self):
        def alert(nid, url):
            return {"id": nid, "type": "reply", "read": False, "contentTitle": f"aviso{nid}", "url": url}

        self.fixture("/api/v1/notifications", {"items": [
            alert(1, "/posts/1521"), alert(2, "/threads/10"), alert(3, "/conversations/4"),
            alert(4, "/conversations/messages/61"), alert(5, "/credits"), alert(6, "/threads/999")]})
        self.opened()
        self.press(ON_ALERTS, "aviso1")
        cases = ((b"", BAR + "─ #21 alice", 1), (b"j", "Hola mundo", 2), (b"j", "anterior", 3),
                 (b"j", BAR + "─ alice", 4))
        for keys, shown, nid in cases:
            del mock_server.WRITES[:]
            self.press(keys + b"\r", shown, "Comando")
            self.assertIn(("PUT", "/api/v1/notifications/read", {"ids": [nid]}), mock_server.WRITES, nid)
            del mock_server.READS[:]
            self.press(b"b", "aviso6", "Comando")
            self.assertIn("/api/v1/notifications", mock_server.READS, nid)
        del mock_server.WRITES[:]
        self.press(b"j\r", "No se puede abrir esta alerta")
        self.press(b"j\r", "No encontrado", "aviso6")
        self.assertEqual(mock_server.WRITES, [])
        self.quit(b"qq")

    def test_open_conversation_is_marked_read_and_refreshes(self):
        self.fixture("/api/v1/conversations", {"items": [
            {"id": 4, "title": "Reciente", "isUnread": True, "newestMessage": None}]})
        self.opened()
        self.press(UP * 2 + b"\r", BAR_MARK + "Reciente")
        self.press(b"\r", "avisado")
        self.assertEqual(mock_server.WRITES, [("PUT", "/api/v1/conversations/4/read", {})])
        old = mock_server.FIXTURES["/api/v1/conversations/4/messages"]
        new = dict(old["items"][1], id=62, bodyHtml="<p>recien llegado</p>")
        self.fixture("/api/v1/conversations/4/messages", {"total": None, "items": old["items"] + [new]})
        mark = len(self.output)
        self.see("recien llegado", since=mark, wait=25)
        self.idle(0.3)  # the rest of that frame
        self.assertEqual("\n".join(self.grid().lines).count("recien llegado"), 1)
        self.assertNotIn(b"Cargando", self.output[mark:])
        self.quit()

    def test_top_bottom_and_position(self):
        self.start("good-key")
        self.see("Foro Libre")
        self.press(b"/dos\r", "Dos")
        self.resize(5, 80)
        self.press(b"\r", "1-3 de 6")
        self.press(b"G", "4-6 de 6", "responde")
        self.press(b"g", "1-3 de 6")
        self.press(b"b", "Dos: x")
        self.press(b"b", "Foro Libre")
        self.press(b"G", BAR_MARK + "  Foro Libre")
        self.press(b"g", BAR + "  " + BAR + "[Recientes]")
        self.quit(b"q")

    def test_help_overlay_and_contextual_keys(self):
        self.opened(None)
        self.see("[/]Buscar")
        self.press(b"?", "AvPág", "primero / último")
        self.press(b"x", "[/]Buscar", "Comando")
        mark = self.press(b"/dos\r", "Dos: x")
        self.assertNotIn(b"[/]Buscar", plain(self.output[mark:]).split(b"Dos: x")[-1])
        mark = self.press(b"\r", "[g/G]Inicio/Fin [n/p]Mensaje", "Comando")
        self.assertNotIn(b"[c]", plain(self.output[mark:]))
        self.quit()

    def drop_fixture(self, path):
        self.addCleanup(mock_server.FIXTURES.__setitem__, path, mock_server.FIXTURES.pop(path))

    def idle(self, seconds):
        deadline = time.monotonic() + seconds
        while time.monotonic() < deadline:
            self.read()

    def grid(self, since=0, rows=24, cols=80, widens=True):
        return Grid(self.output[since:], rows, cols, widens)

    def resized(self, rows, cols):
        """What is drawn after resizing the terminal."""
        self.idle(0.1)
        mark = len(self.output)
        self.resize(rows, cols)
        self.proc.send_signal(signal.SIGWINCH)
        self.see(f"\x1b[{rows};1H", since=mark)
        self.idle(0.1)
        grid = self.grid(mark, rows, cols)
        self.assertEqual(grid.broken, [])
        return grid

    def pressed(self, keys, rows, cols):
        """What is drawn after a key."""
        mark = self.press(keys, f"\x1b[{rows};1H")
        self.idle(0.1)
        return self.grid(mark, rows, cols)

    def status_line(self):
        self.drain()
        return self.output[self.output.rindex(b"\x1b[24;1H"):].decode()

    def test_failed_send_and_polls_do_not_hide_the_draft_path(self):
        key = ("POST", "/api/v1/conversations/3/messages")
        self.addCleanup(mock_server.ANSWERS.__setitem__, key, mock_server.ANSWERS[key])
        mock_server.ANSWERS[key] = (500, {"error": {"message": "Fallo"}})
        self.opened(editor="sleep 1; echo cuerpo >", refresh_ms="300")
        self.press(UP * 2 + b"\r", "Charla")
        self.press(b"\r", "que bola")
        chat = mock_server.FIXTURES["/api/v1/conversations/3"]
        self.drop_fixture("/api/v1/conversations/3")  # from now on every poll fails
        self.see("Error del servidor (404)", since=len(self.output))
        self.press(b"c", "¿Enviar? s/n")
        self.press(b"s", "Borrador: ")
        del mock_server.READS[:]
        self.idle(1)
        self.assertIn("/api/v1/conversations/3", mock_server.READS)
        mock_server.FIXTURES["/api/v1/conversations/3"] = chat  # and now they work again
        self.idle(1)
        self.assertIn("Borrador: ", self.status_line())
        self.assertEqual(len(self.drafts()), 1)
        self.assertIn(self.drafts()[0], self.status_line())
        self.quit()

    def test_key_bar_fits_in_80_columns(self):
        self.opened()
        moving = "[AvPág/RePág]Pantalla [g/G]Inicio/Fin"
        rows, lines = "[↑↓]Mover " + moving, "[↑↓]Línea " + moving + " [n/p]Mensaje"
        listed = "[?]Ayuda [Enter]Abrir [r]Recargar [b]Atrás"
        writing = " [c]Resp [R]Citar [e]Edit [d]Borrar"
        self.see(rows, "[?]Ayuda [Enter]Abrir [/]Buscar [r]Recargar [q]Salir")
        self.press(b"/dos\r", "Dos: x", rows, listed, "Comando")
        self.press(b"\r", "responde", lines, "[?]Ayuda [r]Recargar [b]Atrás" + writing, "Comando")
        self.press(b"bb", "Foro Libre", "[/]Buscar")
        self.press(b"\r", "Normal", rows, listed + " [<>]Pág [c]Nuevo [u]No leído", "Comando")
        self.press(b">", "Larga", "página 2 de 2", "Comando")
        self.press(b"\r", "primera", lines, "[?]Ayuda [r]Recargar [b]Atrás [<>]Pág" + writing, "Comando")
        self.press(b"bb", "Foro Libre", "[/]Buscar")
        self.press(UP * 2 + b"\r", "Charla", rows, listed + " [c]Nuevo", "Comando")
        self.press(b"\r", "que bola", lines, "[?]Ayuda [r]Recargar [b]Atrás [<>]Pág" + writing,
                   "Comando")
        self.press(b"bb", "Foro Libre", "[/]Buscar")
        self.press(UP + b"\r", "reply", "Normal", rows, listed, "Comando")
        self.press(b"b", "Foro Libre", "[/]Buscar")
        self.press(UP + b"\r", "Nuevo", rows, listed + " [<>]Pág [u]No leído", "Comando")
        self.quit(b"qq")

    def open_long_chat(self, rows, refresh_ms="300"):
        self.fixture("/api/v1/conversations", {"items": [
            {"id": 5, "title": "Larga charla", "isUnread": True, "newestMessage": None}]})
        self.opened(refresh_ms=refresh_ms)
        self.press(UP * 2 + b"\r", "Larga charla")
        self.resize(rows, 80)

    def test_conversation_opens_at_its_first_unread_message(self):
        self.open_long_chat(24, refresh_ms="")  # a poll finds it unread again: the fake server does not note the read
        self.press(b"\r", BAR + "─ alice", "página 3 de 3 · 4-20 de 20", "largo")
        self.press(b"g", "previo", "1-17 de 20")
        self.press(b"G", "final")
        self.assertEqual(mock_server.WRITES, [("PUT", "/api/v1/conversations/5/read", {})])
        self.quit()

    def test_conversation_is_read_only_once_its_end_is_in_view(self):
        self.open_long_chat(8)
        self.press(b"\r", "página 3 de 3", "largo")
        del mock_server.READS[:]
        self.idle(1)
        self.assertIn("/api/v1/conversations/5/messages", mock_server.READS)
        self.assertEqual(mock_server.WRITES, [])
        self.press(b"<", "medio", "página 2 de 3")
        self.idle(1)
        self.press(b">", "previo", "página 3 de 3")
        self.assertEqual(mock_server.WRITES, [])
        self.press(b"G", "final")
        self.assertEqual(mock_server.WRITES[0], ("PUT", "/api/v1/conversations/5/read", {}))
        self.quit()

    def test_reply_shows_the_new_post_past_removed_ones(self):
        self.opened()
        self.press(b"/huecos\r", "Huecos: x")
        self.press(b"\r", "primero", "página 1 de 2")
        self.will_write("respuesta")
        self.press(b"c", "¿Enviar? s/n")
        self.press(b"s", "Enviado", "ultimo", "página 2 de 2")
        self.quit()

    def test_colour_and_no_color(self):
        for no_color in ("", "1"):
            self.opened(no_color=no_color)
            self.press(b"/dos\r", "Dos")
            self.press(b"\r", "responde")
            self.assertEqual("\x1b[1;36;40m─ #1".encode() in self.output, not no_color)
            self.press(b"b", "Dos: x", "Comando")
            self.press(b"b", "Foro Libre", "Comando")
            self.press(UP, "Comunidad")
            self.assertEqual(MARK.encode() in self.output, not no_color)
            if no_color:
                self.assertEqual(set(STYLE.findall(self.output)), {b"\x1b[0m", b"\x1b[0;7m"})
                self.assertIn("╔═[ SERMO-CLI ]═", plain(self.output).decode(errors="ignore"))
            self.quit(b"q")

    def assert_framed(self, grid):
        """Every row of the panel has both borders, and nothing was written over them or outside."""
        rows, cols = grid.rows, grid.cols
        self.assertEqual(grid.broken, [])
        self.assertTrue(grid.lines[0].startswith("╔═[ ") and grid.lines[0].endswith("╗"), grid.lines[0])
        self.assertTrue(grid.lines[rows - 3].startswith("╚") and grid.lines[rows - 3].endswith("╝"), grid.lines)
        for row in range(1, rows - 3):
            self.assertIn(grid.cells[row][0] + grid.cells[row][cols - 1], ("║║", "╠╣"), grid.lines[row])

    def test_every_screen_is_framed_at_80x24(self):
        self.opened()
        screens = ((b"", "Foro Libre", "[ Foros ]"), (b"\r", "Normal", "[ Foro: Foro Libre ]"),
                   (b"j\r", "Hola mundo", "[ Tema: Normal ]"), (b"bb" + UP * 3 + b"\r", "reply", "[ Alertas ]"),
                   (b"b" + DOWN + b"\r", "Vieja", "[ Chats ]"), (b"\r", "que bola", "[ Chat: Charla ]"),
                   (b"?", "Pulsa cualquier tecla", "[ Ayuda ]"))
        for keys, text, title in screens:
            if keys.startswith(b"b"):
                for key in keys[:keys.index(b"\x1b")]:
                    self.press(bytes([key]), "Comando")
                keys = keys[keys.index(b"\x1b"):]
            self.press(keys, text, title, *([] if keys == b"?" else ["Comando"])) if keys else self.see("Comando")
            self.idle(0.1)
            grid = self.grid()
            self.assert_framed(grid)
            self.assertIn("[ SERMO-CLI ]", grid.lines[0])
            self.assertIn("[ FCUBA.NET ]", grid.lines[0])
            self.assertIn(title, grid.lines[3])
            self.assertIn(text, "\n".join(grid.lines))
        self.press(b"x", "Comando")
        self.quit()

    def test_any_key_closes_the_help(self):
        self.opened(None)
        for key in (b"q", b"b", b" ", b"\r", ESC, DOWN):
            self.press(b"?", "[ Ayuda ]", "Pulsa cualquier tecla")
            self.press(key, "[ Foros ]", "[q]Salir", "Comando")
        self.quit(b"q")

    def test_wide_text_does_not_break_the_borders(self):
        self.opened(None)
        for keys, text in ((b"/emoji\r", "Búsqueda: emoji"), (b"\r", "fin")):
            self.press(keys, text, "Comando")
            self.idle(0.1)
            self.assert_framed(self.grid())
        grid = self.grid()
        posts = [row for row in grid.cells[4:-3] if row[1] == "│"]
        self.assertGreater(len(posts), 5)
        self.assertEqual({row[78] for row in posts}, {"│"})
        self.assertIn("│ ┌─ #5 admin ─┐", "\n".join(grid.lines))  # text of a post, inside its frame
        self.quit()

    def test_emoji_selector_does_not_move_the_borders(self):
        self.opened(None)
        for search in (b"/corazon\r", b"/corazones\r"):
            for keys, text in ((search, "Cuba"), (b"\r", "intacto")):
                self.press(keys, text, "Comando")
                self.idle(0.1)
                for widens in (True, False):
                    grid = self.grid(widens=widens)
                    with self.subTest(search=search, text=text, widens=widens):
                        self.assert_framed(grid)
                        self.assertTrue(grid.lines[3].startswith("╠═[ "), grid.lines[3])
                        self.assertEqual("[ página 1 de " in grid.lines[3], text == "intacto")
                        self.assertIn(text, "\n".join(grid.lines[4:-3]))
            self.assertEqual(grid.cells[4][1] + grid.cells[4][78], "┌┐")
            self.assertIn(WHEN + " ─┐║", grid.lines[4])
            self.press(b"b", "Comando")
            self.press(b"b", "Foro Libre", "Comando")
        self.quit(b"q")

    def test_help_shows_every_line_or_scrolls(self):
        last = "R e d           citar, editar, borrar"
        self.opened(None)
        for rows, cols in ((24, 80), (20, 80), (19, 80)):
            self.resized(rows, cols)
            for key in (DOWN, b"x"):
                grid = self.pressed(b"?", rows, cols)
                self.assert_framed(grid)
                self.assertIn("── Moverse", grid.lines[4 if rows == 24 else 1])
                self.assertIn(last, "\n".join(grid.lines))
                self.press(key, "[ Foros ]", "Comando")
        for rows, cols in ((12, 80), (9, 80), (5, 24)):
            self.resized(rows, cols)
            for end in (b"G", DOWN * 15, b" " * 15):
                with self.subTest(rows=rows, cols=cols, end=end):
                    grid = self.pressed(b"?", rows, cols)
                    self.assertIn("de 15", grid.lines[0])
                    self.assertIn("más", grid.lines[-1])
                    self.assertNotIn("R e d", "\n".join(grid.lines))
                    grid = self.pressed(end, rows, cols)
                    self.assertIn("R e d", "\n".join(grid.lines))
                    self.assertIn("15 de 15", grid.lines[0])
                    self.assertIn("Moverse", "\n".join(self.pressed(b"g", rows, cols).lines))
                    self.assertNotIn("Ayuda", self.pressed(b"x", rows, cols).lines[0])
        self.assertIn("── Moverse", self.pressed(b"?", rows, cols).lines[1])
        os.write(self.master, b"G")
        self.assertIn("── Moverse", self.resized(24, 80).lines[4])  # it fits again
        self.press(DOWN, "[ Foros ]", "Comando")
        self.quit(b"q")

    def test_narrow_post_headers_keep_number_and_author(self):
        self.opened(None)
        self.press(b"/lejos\r", "Nuevo: x")
        self.press(b"\r", "sin leer", "Comando")
        for cols, header in ((30, "--- #21 alice " + WHEN), (24, "--- #21 alice 2026-01-02"), (23, "--- #21 alice"),
                             (13, "--- #21 alice")):
            with self.subTest(cols=cols):
                lines = [line.rstrip() for line in self.resized(24, cols).lines]
                self.assertIn(header, lines)
        self.resized(24, 80)
        self.quit()

    def test_long_author_outlives_the_date(self):
        name = "a" * 22
        self.fixture("/api/v1/threads/14/posts", {"items": [
            dict(mock_server.post(140, 0, "abre"), author=dict(mock_server.ALICE, username=name))]})
        self.opened(None)
        self.press(b"/dos\r", "Dos: x")
        self.press(b"\r", "abre", "Comando")
        for cols, end in ((80, " " + WHEN + " ─┐"), (45, " 2026-01-02 ─┐"), (40, "───┐")):
            with self.subTest(cols=cols):
                grid = self.resized(24, cols)
                self.assert_framed(grid)
                self.assertRegex("\n".join(grid.lines), f"║┌─ #0 {name} ─*{end}║")
        self.resized(24, 80)
        self.quit()

    def test_narrow_lists_keep_their_details(self):
        self.opened()
        self.press(b"\r", "Normal", "Comando")
        for cols, shown in ((80, r"alice +2  2026-01-02"), (60, r"alice +2  2026-01-02"), (40, r"alice +2 "),
                            (34, "alice")):
            with self.subTest(cols=cols):
                grid = self.resized(24, cols)
                self.assertRegex("\n".join(grid.lines), "Normal.* " + shown)
                if cols >= 40:
                    self.assert_framed(grid)
                    self.assertRegex(grid.lines[1 if cols < 78 else 4], "Tema +Autor +Resp")
        self.resized(24, 80)
        self.press(b"b", "Foro Libre", "Comando")
        self.press(UP * 3 + b"\r", "reply", "Comando")
        for cols in (70, 60, 40):
            with self.subTest(cols=cols):
                self.assertRegex("\n".join(self.resized(24, cols).lines), r"\* reply +Norm.* /hilos/10 ")
        self.resized(24, 80)
        self.press(b"b", "Foro Libre", "Comando")
        self.quit(b"q")

    def test_banner_fits_in_78_columns(self):
        self.opened()
        for cols in (78, 80):
            grid = self.resized(24, cols)
            self.assert_framed(grid)
            self.assertIn("▒▓█ FCUBA.NET █▓▒ ", grid.lines[1])
            self.assertIn(" Usuario: Miembro ", grid.lines[1])
            self.assertRegex(grid.lines[2], "Foro en modo texto +Foros sin leer: 1 ")
        self.quit(b"q")

    def test_sizes_from_tiny_to_large(self):
        self.opened(None)
        self.press(b"/emoji\r", "Comando")
        self.press(b"\r", "corto", "Comando")
        for key in (b"", b"b", b"b", b"?"):
            if key:
                self.press(key, "Pulsa" if key == b"?" else "Comando")
            for rows, cols in ((60, 200), (24, 80), (24, 77), (19, 80), (10, 40), (9, 80), (24, 39), (4, 20), (2, 5), (1, 1)):
                self.idle(0.1)
                mark = len(self.output)
                self.resize(rows, cols)
                self.proc.send_signal(signal.SIGWINCH)
                self.see(f"\x1b[{rows};1H", since=mark)
                self.idle(0.1)
                with self.subTest(key=key, rows=rows, cols=cols):
                    grid = self.grid(mark, rows, cols)
                    self.assertEqual(grid.broken, [])
                    if rows >= 10 and cols >= 40:
                        self.assert_framed(grid)
            self.resize(24, 80)
            self.proc.send_signal(signal.SIGWINCH)
            self.idle(0.2)
        self.press(b"x", "Comando")
        self.quit(b"q")


# Stands in for xdg-open (and open): records its arguments, its standard streams and its session.
FAKE_OPENER = """#!/usr/bin/env python3
import json, os, sys
null = os.stat(os.devnull).st_rdev
quiet = [os.fstat(fd).st_rdev == null for fd in (0, 1, 2)]
with open(os.environ["FAKE_OPENED"], "a", encoding="utf-8") as out:
    out.write(json.dumps([sys.argv[1:], quiet, os.getsid(0)]) + "\\n")
"""


def read_bytes(path):
    with open(path, "rb") as src:
        return src.read()


def attachment_env(tmp):
    """A home, a cache, a graphical session and a fake opener, all inside tmp."""
    dirs = {name: os.path.join(tmp, name) for name in ("home", "cache", "bin", "work")}
    for path in dirs.values():
        os.mkdir(path)
    for name in ("xdg-open", "open"):
        with open(os.path.join(dirs["bin"], name), "w", encoding="utf-8") as out:
            out.write(FAKE_OPENER)
        os.chmod(os.path.join(dirs["bin"], name), 0o700)
    env = {"HOME": dirs["home"], "XDG_CACHE_HOME": dirs["cache"], "DISPLAY": ":0", "WAYLAND_DISPLAY": "",
           "PATH": dirs["bin"] + os.pathsep + os.environ["PATH"], "FAKE_OPENED": os.path.join(tmp, "opened")}
    return dirs, env


def opened(env, count):
    """What the fake opener was given, once it has run count times."""
    deadline = time.monotonic() + 10
    while True:
        lines = []
        if os.path.exists(env["FAKE_OPENED"]):
            with open(env["FAKE_OPENED"], encoding="utf-8") as src:
                lines = src.read().splitlines(keepends=True)
        if len(lines) >= count and all(line.endswith("\n") for line in lines) or time.monotonic() > deadline:
            return [json.loads(line) for line in lines]
        time.sleep(0.05)


# The first bytes that each type the opener gets must have.
SIGNATURES = (
    ("image/jpeg", "jpg", b"\xff\xd8\xff\xe0"), ("image/png", "png", b"\x89PNG\r\n\x1a\n"),
    ("image/gif", "gif", b"GIF87a"), ("image/gif", "gif", b"GIF89a"),
    ("image/webp", "webp", b"RIFF\x24\0\0\0WEBP"), ("video/mp4", "mp4", b"\0\0\0\x20ftypisom"),
    ("video/webm", "webm", b"\x1a\x45\xdf\xa3"), ("video/quicktime", "mov", b"\0\0\0\x14ftypqt  "),
    ("audio/mpeg", "mp3", b"ID3\x02\0"), ("audio/mpeg", "mp3", b"ID3\x03\0"), ("audio/mpeg", "mp3", b"ID3\x04\0"),
    ("audio/mpeg", "mp3", b"\xff\xf2\x10"), ("audio/mpeg", "mp3", b"\xff\xf3\x40"),
    ("audio/mpeg", "mp3", b"\xff\xfa\x90"), ("audio/mpeg", "mp3", b"\xff\xfb\xe0"),
    ("audio/mp4", "m4a", b"\0\0\0\x20ftypM4A "), ("audio/ogg", "ogg", b"OggS\0"),
    ("audio/wav", "wav", b"RIFF\x24\0\0\0WAVE"), ("application/pdf", "pdf", b"%PDF-"),
)
# Declared as one type, but something else.
IMPOSTORS = (
    ("image/png", b"<!DOCTYPE html><script>alert(1)</script>"), ("image/png", b"#!/bin/sh\nrm -rf x\n"),
    ("image/png", b"MZ\x90\0\x03\0\0\0"), ("image/png", b"%!PS-Adobe-3.0\n"), ("image/png", b"PK\x03\x04" * 4),
    ("video/mp4", b"%!PSftypisom\n"), ("image/webp", b"RIFF\x24\0\0\0WAVE"), ("image/png", b"\x89PNG"),
    ("video/quicktime", b"\0\0\0\x14fty"), ("audio/mpeg", b"\xff\xf1\x90"), ("image/jpeg", b""),
    ("audio/mpeg", b"ID3<html>"), ("audio/mpeg", b"ID3\x05\0"), ("audio/mpeg", b"ID3\x04"), ("audio/ogg", b"OggS<html>"),
    ("audio/mpeg", b"\xff\xfb\n<html>"), ("audio/mpeg", b"\xff\xfb\xf0"), ("audio/mpeg", b"\xff\xfb"),
)


class Attachments(unittest.TestCase):
    """The lines per attachment, attachment and open-attachment."""

    def setUp(self):
        mock_server.reset_auth()
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.dirs, extra = attachment_env(tmp.name)
        self.work, self.cache = self.dirs["work"], os.path.join(self.dirs["cache"], "sermo")
        self.env = dict(os.environ, XDG_CONFIG_HOME=tmp.name, SERMO_BASE_URL=Cli.base, **extra)
        self.config = os.path.join(tmp.name, "sermo", "config")
        del mock_server.FILE_LOG[:]

    def run_cli(self, *args, stdin="", **kwargs):
        done = subprocess.run([os.path.join(BUILD, "sermo"), *args], input=stdin, env=self.env, cwd=self.work,
                              capture_output=True, text=True, timeout=60, **kwargs)
        return done.returncode, done.stdout, done.stderr

    def login(self):
        self.assertEqual(self.run_cli("login", "--key", stdin="good-key\n")[0], 0)

    def save(self, fid, name, *args):
        self.assertEqual(self.run_cli("attachment", str(fid), *args), (0, name + "\n", ""), fid)
        return read_bytes(os.path.join(self.work, name))

    def refused(self, *args, **kwargs):
        """The error of a download that must fail and leave no file behind."""
        before = sorted(os.listdir(self.work))
        code, out, err = self.run_cli(*args, **kwargs)
        self.assertEqual((code, out), (1, ""), args)
        self.assertEqual(sorted(os.listdir(self.work)), before, args)
        return err

    def test_reading_lists_attachments_and_downloads_nothing(self):
        code, out, err = self.run_cli("thread", "20")
        self.assertEqual((code, err), (0, ""))
        self.assertIn(f"una foto\nAdjunto 191937: foto.jpg (184 KB)\n--- 2001 #1 alice {WHEN}\n"
                      "varios\nAdjunto 2: datos.zip (2 KB)\nAdjunto 3: adjunto-3 (9 B)\nAdjunto 4: evil (9 B)\n"
                      "--- 2002", out)
        self.assertTrue(out.endswith("nada\n"), out)
        self.login()
        code, out, err = self.run_cli("chat", "6")
        self.assertEqual((code, err), (0, ""))
        self.assertTrue(out.endswith("mira\nAdjunto 191937: foto.jpg (184 KB)\nAdjunto 3: adjunto-3 (9 B)\n"), out)
        self.assertEqual(mock_server.FILE_LOG, [])

    def test_download_is_byte_for_byte_and_private(self):
        self.assertEqual(self.save(191937, "foto.jpg"), mock_server.PHOTO)
        self.assertEqual(stat.S_IMODE(os.stat(os.path.join(self.work, "foto.jpg")).st_mode), 0o600)
        self.assertEqual(os.listdir(self.work), ["foto.jpg"])

    def test_download_larger_than_the_response_limit(self):
        self.assertGreater(len(mock_server.BIG), 8 * 1024 * 1024)
        self.assertEqual(self.save(9, "grande.bin"), mock_server.BIG)

    def test_names_from_the_server_are_made_safe(self):
        for fid, name in ((4, "evil"), (5, "b"), (6, "x [31m y .txt"), (7, "\u00f1" * 57 + ".jpeg"), (8, "oculto"),
                          (3, "adjunto-3"), (15, "adjunto-15")):
            self.assertEqual(self.save(fid, name), mock_server.FILES[fid]["data"], fid)
        self.assertEqual(len(os.listdir(self.work)), 7)

    def test_taken_names_get_a_number(self):
        with open(os.path.join(self.work, "foto.jpg"), "w", encoding="utf-8") as out:
            out.write("mia")
        os.symlink("nowhere", os.path.join(self.work, "foto-1.jpg"))
        self.assertEqual(self.save(191937, "foto-2.jpg"), mock_server.PHOTO)
        self.assertEqual(self.save(191937, "foto-3.jpg"), mock_server.PHOTO)
        self.assertEqual(read_bytes(os.path.join(self.work, "foto.jpg")), b"mia")
        self.assertFalse(os.path.exists(os.path.join(self.work, "nowhere")))
        self.save(3, "adjunto-3")
        self.save(3, "adjunto-3-1")

    def test_out_saves_there_and_never_replaces(self):
        target = os.path.join(self.dirs["home"], "mio.bin")
        self.assertEqual(self.run_cli("attachment", "191937", "--out", target), (0, target + "\n", ""))
        self.assertEqual(read_bytes(target), mock_server.PHOTO)
        self.assertEqual(self.save(3, "aqui", "--out", "aqui"), mock_server.FILES[3]["data"])
        del mock_server.FILE_LOG[:]
        self.assertEqual(self.run_cli("attachment", "3", "--out", target), (1, "", f"Ya existe: {target}\n"))
        self.assertEqual(self.refused("attachment", "3", "--out", "aqui"), "Ya existe: aqui\n")
        self.assertEqual(read_bytes(target), mock_server.PHOTO)
        self.assertIn("nada/x", self.refused("attachment", "3", "--out", "nada/x"))

    def test_broken_downloads_leave_nothing(self):
        for fid in (10, 11, 12, 13):
            self.assertIn("Error de conexión", self.refused("attachment", str(fid)), fid)
            self.refused("attachment", str(fid), "--out", "salida")

    def test_full_disk_leaves_nothing(self):
        def limit():
            signal.signal(signal.SIGXFSZ, signal.SIG_IGN)
            resource.setrlimit(resource.RLIMIT_FSIZE, (1000, 1000))

        self.assertIn("No se pudo escribir", self.refused("attachment", "191937", preexec_fn=limit))

    def test_interrupted_download_leaves_nothing(self):
        proc = subprocess.Popen([os.path.join(BUILD, "sermo"), "attachment", "14"], env=self.env, cwd=self.work)
        self.addCleanup(proc.wait)
        self.addCleanup(proc.kill)
        deadline = time.monotonic() + 10
        while not os.listdir(self.work) and time.monotonic() < deadline:
            time.sleep(0.05)
        self.assertTrue(os.listdir(self.work))
        proc.send_signal(signal.SIGINT)
        self.assertEqual(proc.wait(10), -signal.SIGINT)
        self.assertEqual(os.listdir(self.work), [])

    def test_refusals(self):
        self.assertEqual(self.refused("attachment", "404"), "Error del servidor (404): No encontrado\n")
        self.assertEqual(self.refused("attachment", "403"), "Error del servidor (403): Sin acceso\n")
        self.assertEqual(self.refused("attachment", "401"), "Error del servidor (401): unauthorized\n")
        self.login()
        self.assertEqual(self.refused("attachment", "401"), EXPIRED)
        self.assertEqual(self.refused("open-attachment", "404"), "Error del servidor (404): No encontrado\n")
        for args in (("attachment",), ("attachment", "x"), ("attachment", "3", "--out"), ("attachment", "3", "y"),
                     ("open-attachment",), ("open-attachment", "0"), ("open-attachment", "3", "4")):
            code, out, err = self.run_cli(*args)
            self.assertEqual((code, out), (2, ""), args)
            self.assertIn("Uso: sermo", err)

    def test_credential_goes_only_to_the_base_url(self):
        other = socket.create_server(("127.0.0.1", 0))
        self.addCleanup(other.close)
        self.addCleanup(mock_server.ELSEWHERE.__setitem__, "url", mock_server.ELSEWHERE["url"])
        mock_server.ELSEWHERE["url"] = f"http://127.0.0.1:{other.getsockname()[1]}"
        self.save(3, "adjunto-3")
        self.assertEqual([auth for _, auth in mock_server.FILE_LOG], [None, None])
        self.login()
        del mock_server.FILE_LOG[:]
        self.save(3, "adjunto-3-1")
        self.assertEqual(self.run_cli("open-attachment", "3")[0], 0)
        self.assertEqual({auth for _, auth in mock_server.FILE_LOG}, {"Bearer good-key"})
        (argv, _, _), = opened(self.env, 1)
        self.assertEqual(argv, [os.path.join(self.cache, "3.png")])
        other.setblocking(False)
        self.assertRaises(BlockingIOError, other.accept)

    def test_open_uses_the_cache_with_the_extension_of_the_type(self):
        target = os.path.join(self.cache, "191937.jpg")
        self.assertEqual(self.run_cli("open-attachment", "191937"), (0, "Abierto: foto.jpg\n", ""))
        (argv, quiet, session), = opened(self.env, 1)
        self.assertEqual((argv, quiet), ([target], [True, True, True]))
        self.assertNotEqual(session, os.getsid(0))
        self.assertEqual(read_bytes(target), mock_server.PHOTO)
        self.assertEqual(stat.S_IMODE(os.stat(target).st_mode), 0o600)
        self.assertEqual(stat.S_IMODE(os.stat(self.cache).st_mode), 0o700)
        del mock_server.FILE_LOG[:]
        self.assertEqual(self.run_cli("open-attachment", "191937")[0], 0)
        self.assertEqual([path for path, _ in mock_server.FILE_LOG], ["/api/v1/files/191937/metadata"])
        with open(target, "wb") as out:
            out.write(b"cortado")
        self.assertEqual(self.run_cli("open-attachment", "191937")[0], 0)
        self.assertEqual(read_bytes(target), mock_server.PHOTO)
        self.assertEqual(len(opened(self.env, 3)), 3)
        self.assertEqual(os.listdir(self.work), [])

    def test_open_deletes_only_old_cached_files(self):
        os.makedirs(self.cache)
        day_old = time.time() - 25 * 3600
        names = ["1.jpg", "22.pdf", "3.exe", "a1.jpg", "4.jpg.bak", "notas", "5.png"]
        for name in names:
            path = os.path.join(self.cache, name)
            with open(path, "wb"):
                pass
            if name != "5.png":
                os.utime(path, (day_old, day_old))
        self.assertEqual(self.run_cli("open-attachment", "3")[0], 0)
        self.assertEqual(sorted(os.listdir(self.cache)), ["3.exe", "3.png", "4.jpg.bak", "5.png", "a1.jpg", "notas"])

    def test_open_without_xdg_cache_home_uses_dot_cache(self):
        del self.env["XDG_CACHE_HOME"]
        self.assertEqual(self.run_cli("open-attachment", "3")[0], 0)
        self.assertEqual(opened(self.env, 1)[0][0], [os.path.join(self.dirs["home"], ".cache", "sermo", "3.png")])

    def test_other_types_are_saved_and_not_opened(self):
        for fid, name in ((2, "datos.zip"), (15, "adjunto-15"), (9, "grande.bin")):
            self.assertEqual(self.run_cli("open-attachment", str(fid)), (0, f"Guardado en {name}\n", ""))
        self.assertEqual(sorted(os.listdir(self.work)), ["adjunto-15", "datos.zip", "grande.bin"])
        self.assertFalse(os.path.exists(self.env["FAKE_OPENED"]))
        self.assertFalse(os.path.exists(self.cache))

    @unittest.skipIf(sys.platform == "darwin", "macOS always has a graphical session")
    def test_without_a_graphical_session_it_is_saved(self):
        self.env["DISPLAY"] = ""
        self.assertEqual(self.run_cli("open-attachment", "191937"), (0, "Guardado en foto.jpg\n", ""))
        self.assertFalse(os.path.exists(self.env["FAKE_OPENED"]))
        del self.env["DISPLAY"]
        self.env["WAYLAND_DISPLAY"] = "wayland-0"
        self.assertEqual(self.run_cli("open-attachment", "3")[0], 0)
        self.assertEqual(len(opened(self.env, 1)), 1)

    def test_opener_that_cannot_run(self):
        self.env["PATH"] = self.work
        target = os.path.join(self.cache, "3.png")
        self.assertEqual(self.run_cli("open-attachment", "3"), (1, "", f"No se pudo abrir; guardado en {target}\n"))
        self.assertEqual(read_bytes(target), mock_server.FILES[3]["data"])

    def add_file(self, fid, name, kind, data, mode=None):
        self.addCleanup(mock_server.FILES.pop, fid, None)
        mock_server.add_file(fid, name, kind, data, mode)

    def test_a_file_that_starts_like_its_type_is_opened(self):
        for i, (kind, ext, data) in enumerate(SIGNATURES):
            fid = 100 + i
            self.add_file(fid, "bien", kind, data + b"resto")
            self.assertEqual(self.run_cli("open-attachment", str(fid)), (0, "Abierto: bien\n", ""), data)
            self.assertEqual(opened(self.env, i + 1)[i][0], [os.path.join(self.cache, f"{fid}.{ext}")])

    def test_a_file_that_does_not_start_like_its_type_is_saved_and_not_opened(self):
        for i, (kind, data) in enumerate(IMPOSTORS):
            fid, name = 200 + i, f"malo{i}"
            self.add_file(fid, name, kind, data)
            self.assertEqual(self.run_cli("open-attachment", str(fid)),
                             (1, "", f"No se pudo abrir; guardado en {name}\n"), data)
            self.assertEqual(read_bytes(os.path.join(self.work, name)), data)
        self.assertEqual(os.listdir(self.cache), [])
        self.assertFalse(os.path.exists(self.env["FAKE_OPENED"]))

    def test_text_is_saved_and_not_opened(self):
        self.assertEqual(self.run_cli("open-attachment", "6"), (0, "Guardado en x [31m y .txt\n", ""))
        self.assertFalse(os.path.exists(self.env["FAKE_OPENED"]))
        self.assertFalse(os.path.exists(self.cache))

    def test_a_cached_file_that_does_not_match_is_not_opened(self):
        self.assertEqual(self.run_cli("open-attachment", "3")[0], 0)
        opened(self.env, 1)
        with open(os.path.join(self.cache, "3.png"), "wb") as out:
            out.write(b"#!/bin/sh")
        self.assertEqual(self.run_cli("open-attachment", "3"), (1, "", "No se pudo abrir; guardado en adjunto-3\n"))
        self.assertEqual(os.listdir(self.cache), [])
        self.assertEqual(len(opened(self.env, 1)), 1)

    def test_a_length_other_than_the_size_of_the_file_is_refused(self):
        for fid, mode in ((300, "bigger"), (301, "smaller")):
            self.add_file(fid, "otro.png", "image/png", mock_server.FILES[3]["data"], mode)
            for command in ("attachment", "open-attachment"):
                self.assertIn("el archivo no mide lo anunciado", self.refused(command, str(fid)), (command, mode))
        self.assertEqual(os.listdir(self.cache), [])
        self.assertFalse(os.path.exists(self.env["FAKE_OPENED"]))

    def test_characters_that_turn_or_hide_text_are_not_printed(self):
        code, out, err = self.run_cli("thread", "23")
        self.assertEqual((code, err), (0, ""))
        self.assertIn("#23 Giro al reves (", out)
        self.assertIn(" ana ", out)
        self.assertIn("abcd ef\nAdjunto 3: gpj.exe (9 B)\n", out)
        self.assertNotIn("\u202e", out)


def zombies(parent):
    if sys.platform != "linux":
        listed = subprocess.run(["ps", "-A", "-o", "ppid=", "-o", "stat="], capture_output=True, text=True, check=True)
        rows = [line.split() for line in listed.stdout.splitlines()]
        return [row for row in rows if row[0] == str(parent) and row[1].startswith("Z")]
    found = []
    for pid in filter(str.isdigit, os.listdir("/proc")):
        try:
            with open(f"/proc/{pid}/stat", encoding="utf-8", errors="replace") as src:
                fields = src.read().rsplit(")", 1)[1].split()
        except OSError:
            continue
        if fields[0] == "Z" and int(fields[1]) == parent:
            found.append(pid)
    return found


class TuiAttachments(Terminal):
    idle, grid, assert_framed, fixture = Everyday.idle, Everyday.grid, Everyday.assert_framed, Everyday.fixture

    def open_thread(self, **changes):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.dirs, env = attachment_env(tmp.name)
        env.update(changes)
        self.env = env
        del mock_server.FILE_LOG[:]
        self.start("good-key", extra=env)
        self.see("Foro Libre")
        self.press(b"/adjuntos\r", "Adjuntos: x")
        self.press(b"\r", "Adjunto: foto.jpg (184 KB)", "Comando")

    def test_line_in_the_box_and_keys_that_fit(self):
        self.open_thread()
        self.idle(0.1)
        grid = self.grid()
        self.assert_framed(grid)
        text = "\n".join(grid.lines)
        for line in ("│ Adjunto: foto.jpg (184 KB)", "│ Adjunto: datos.zip (2 KB)", "│ Adjunto: adjunto-3 (9 B)"):
            self.assertIn(line, text)
        bar = "[?]Ayuda [r]Recargar [b]Atrás %s[o]Ver [c]Resp [R]Citar [e]Edit [d]Borrar"
        self.assertIn(bar % "", grid.lines[22])
        thread = mock_server.FIXTURES["/api/v1/threads/20"]
        long = dict(thread, thread=dict(thread["thread"], replyCount=45))
        self.fixture("/api/v1/threads/20", long)  # with pages it is the longest bar there is
        self.press(b"r", "página 1 de 3", "Comando")
        self.idle(0.1)
        self.assertIn(bar % "[<>]Pág ", self.grid().lines[22])
        self.press(b"nn", BAR + "─ #2 alice", "Comando")
        self.idle(0.1)
        bar = self.grid().lines[22]
        self.assertNotIn("[o]", bar)
        self.assertIn("[r]Recargar", bar)
        self.press(b"o", "Este mensaje no tiene adjuntos")
        self.press(b"?", "abrir su adjunto")
        self.press(b"x", "Comando")
        self.assertEqual(mock_server.FILE_LOG, [])
        self.quit(b"qqq")

    def test_o_opens_one_attachment_after_the_other(self):
        self.open_thread()
        cache = os.path.join(self.dirs["cache"], "sermo")
        self.press(b"o", "Descargando foto.jpg (184 KB)...", "Abierto: foto.jpg")
        self.assertEqual(opened(self.env, 1)[0][:2], [[os.path.join(cache, "191937.jpg")], [True, True, True]])
        self.assertNotEqual(opened(self.env, 1)[0][2], self.proc.pid)  # it leads its own session
        self.assertEqual(zombies(self.proc.pid), [])
        self.press(b"n", BAR + "─ #1 alice", "Comando")
        saved = os.path.join(self.dirs["home"], "datos.zip")
        self.press(b"o", "Descargando datos.zip (2 KB)...", "Guardado en " + saved)
        self.assertTrue(os.path.exists(saved))
        self.press(b"o", "Abierto 2 de 3: adjunto-3. Pulsa o para el siguiente")
        self.press(b"o", "Abierto 3 de 3: evil. Pulsa o para el siguiente")
        self.press(b"o", "Guardado en " + saved[:-4] + "-1.zip")
        self.press(b"p", BAR + "─ #0 alice", "Comando")
        self.press(b"n", BAR + "─ #1 alice", "Comando")
        self.press(b"o", "Guardado en " + saved[:-4] + "-2.zip")  # the first one again
        del mock_server.FILE_LOG[:]
        self.press(b"p", BAR + "─ #0 alice", "Comando")
        self.press(b"o", "Abierto: foto.jpg")
        self.assertEqual(mock_server.FILE_LOG, [])  # cached, and its facts came with the post
        self.assertEqual(len(opened(self.env, 4)), 4)
        self.quit(b"qqq")

    def test_o_without_a_graphical_session_saves_in_home(self):
        self.open_thread(DISPLAY="")
        target = os.path.join(self.dirs["home"], "foto.jpg")
        self.press(b"o", "Guardado en " + target)
        self.assertEqual(read_bytes(target), mock_server.PHOTO)
        self.assertFalse(os.path.exists(self.env["FAKE_OPENED"]))
        self.quit(b"qqq")

    def test_o_saves_a_file_that_does_not_start_like_its_type(self):
        page = b"<html>".ljust(len(mock_server.PHOTO))
        self.addCleanup(mock_server.FILES[191937].__setitem__, "data", mock_server.PHOTO)
        mock_server.FILES[191937]["data"] = page
        self.open_thread()
        target = os.path.join(self.dirs["home"], "foto.jpg")
        self.press(b"o", "No se pudo abrir; guardado en " + target)
        self.assertEqual(read_bytes(target), page)
        self.assertEqual(os.listdir(os.path.join(self.dirs["cache"], "sermo")), [])
        self.assertFalse(os.path.exists(self.env["FAKE_OPENED"]))
        self.quit(b"qqq")

    def test_characters_that_turn_or_hide_text_are_not_drawn(self):
        self.start("good-key")
        self.see("Foro Libre")
        self.press(b"/ocultos\r", "Giro al reves: x")
        self.press(b"\r", "abcd ef", "Adjunto: gpj.exe (9 B)", "Comando")
        self.see(" ana ")
        self.assertNotIn("\u202e".encode(), self.output)
        self.quit(b"qqq")

    def test_o_reports_a_missing_opener_and_a_refused_download(self):
        self.open_thread(PATH="/nonexistent")
        self.press(b"o", "No se pudo abrir; guardado en " + self.dirs["cache"])
        self.addCleanup(mock_server.FILES[3].__setitem__, "mode", None)
        mock_server.FILES[3]["mode"] = 404
        self.press(b"n", BAR + "─ #1 alice", "Comando")
        self.press(b"o", "Guardado en ")
        self.press(b"o", "Error del servidor (404): No encontrado")
        self.quit(b"qqq")


def main():
    mock_server.attachment_fixtures()
    server = mock_server.start()
    threading.Thread(target=server.serve_forever, daemon=True).start()
    Cli.base = f"http://127.0.0.1:{server.server_port}"
    unit = subprocess.run([os.path.join(BUILD, "test_unit")], timeout=60,
                          env=dict(os.environ, SERMO_BASE_URL=Cli.base))
    cli = unittest.main(argv=sys.argv[:1], exit=False).result
    server.shutdown()
    return 0 if unit.returncode == 0 and cli.wasSuccessful() else 1


if __name__ == "__main__":
    sys.exit(main())
