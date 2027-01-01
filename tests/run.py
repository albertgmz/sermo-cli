#!/usr/bin/env python3
"""Runs the C unit tests and the CLI tests against the mock server (no network)."""
import fcntl
import os
import pty
import re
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
import unittest

import mock_server

BUILD = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "build")
EXPIRED = "Clave API inválida o revocada. Ejecuta: fcuba login\n"
WHEN = "2026-01-02 03:04"


class Cli(unittest.TestCase):
    base = ""

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.env = dict(os.environ, XDG_CONFIG_HOME=tmp.name, FCUBA_BASE_URL=self.base)
        self.config = os.path.join(tmp.name, "fcuba_minimal", "config")

    def run_cli(self, *args, stdin=""):
        done = subprocess.run([os.path.join(BUILD, "fcuba"), *args], input=stdin, env=self.env,
                              capture_output=True, text=True, timeout=30)
        return done.returncode, done.stdout, done.stderr

    def login(self):
        self.assertEqual(self.run_cli("login", stdin="  good-key \n"),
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
            code, out, err = self.run_cli("login", stdin=key)
            self.assertEqual((code, out), (1, ""), key)
            self.assertTrue(err, key)
            self.assertFalse(os.path.exists(self.config), key)

    def test_base_url_without_scheme_is_rejected(self):
        os.makedirs(os.path.dirname(self.config))
        with open(self.config, "w", encoding="utf-8") as out:
            out.write("api_key=good-key\nbase_url=key.invalid\n")
        del self.env["FCUBA_BASE_URL"]
        code, out, err = self.run_cli("whoami")
        self.assertEqual((code, out), (1, ""))
        self.assertIn("URL no admitida", err)
        self.assertNotIn("good-key", err)

    def test_private_commands_without_key(self):
        for args in (["whoami"], ["alerts"], ["chats"], ["chat", "3"]):
            code, out, err = self.run_cli(*args)
            self.assertEqual((code, out), (1, ""), args)
            self.assertIn("fcuba login", err)

    def test_revoked_key(self):
        os.makedirs(os.path.dirname(self.config))
        with open(self.config, "w", encoding="utf-8") as out:
            out.write("api_key=revoked\n")
        self.assertEqual(self.run_cli("whoami"), (1, "", EXPIRED))
        self.assertEqual(self.run_cli("forums"), (1, "", EXPIRED))

    def test_forums_and_threads(self):
        self.expect(["forums"], ["43\tcategory\t0\tComunidad\t0", "44\tforum\t1\tForo Libre\t7"])
        self.expect(["threads", "44", "--page", "1", "--limit", "5"],
                    ["9\t2\t1\tFijo\talice\t", f"10\t2\t0\tNormal  [31m\talice\t{WHEN}",
                     "11\t2\t0\tAnon\tInvitado\t"])

    def test_thread(self):
        self.expect(["thread", "10"], ["#10 Normal (página 1 de 1)", f"--- 100 #0 alice {WHEN}", "Hola mundo"])
        self.expect(["thread", "10", "--limit", "2", "--page", "2"],
                    ["#10 Normal (página 2 de 2)", f"--- 100 #0 alice {WHEN}", "Hola mundo"])

    def test_body_cannot_forge_a_post_header(self):
        self.expect(["thread", "13"], ["#13 Falsa (página 1 de 1)", f"--- 300 #0 alice {WHEN}",
                                       " --- 99 #5 admin 2027-01-01 10:00", " --- #5 admin 2027-01-01 10:00"])

    def test_key_is_never_sent_in_cleartext_to_a_remote_host(self):
        self.login()
        # 0.0.0.0 reaches this machine but is not a loopback address, so a leak would show up here.
        with socket.create_server(("0.0.0.0", 0)) as listener:
            for host in ("0.0.0.0", "192.0.2.1"):
                self.env["FCUBA_BASE_URL"] = f"http://{host}:{listener.getsockname()[1]}"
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

    def test_usage(self):
        bad = (["nope"], ["threads"], ["threads", "x"], ["threads", "1/../2"], ["thread", "10", "--page"],
               ["thread", "10", "--page", "0"], ["thread", "10", "--limit", "101"], ["search"],
               ["login", "key"], ["forums", "extra"])
        for args in bad:
            code, out, err = self.run_cli(*args)
            self.assertEqual((code, out), (2, ""), args)
            self.assertIn("fcuba", err)

    def test_tui_needs_a_terminal(self):
        for args in ([], ["tui"]):
            self.assertEqual(self.run_cli(*args), (1, "", "La interfaz necesita un terminal\n"))


UP, DOWN, ESC = b"\x1b[A", b"\x1b[B", b"\x1b"
# Every escape sequence the TUI itself may write; anything else came from the server.
OWN_ESCAPES = re.compile(rb"\x1b\[(\?1049[hl]|\?25[hl]|\d+;1H|2K|2J|7m|0m)")


class Tui(unittest.TestCase):
    def start(self, key=None, command="tui"):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        if key:
            os.mkdir(os.path.join(tmp.name, "fcuba_minimal"))
            with open(os.path.join(tmp.name, "fcuba_minimal", "config"), "w", encoding="utf-8") as out:
                out.write(f"api_key={key}\n")
        env = dict(os.environ, XDG_CONFIG_HOME=tmp.name, FCUBA_BASE_URL=Cli.base, LC_ALL="C")
        self.master, self.slave = pty.openpty()
        self.addCleanup(os.close, self.master)
        self.addCleanup(os.close, self.slave)
        self.resize(24, 80)
        self.tty = termios.tcgetattr(self.slave)
        self.output = b""
        self.proc = subprocess.Popen([os.path.join(BUILD, "fcuba"), command], env=env, stdin=self.slave,
                                     stdout=self.slave, stderr=self.slave)
        self.addCleanup(self.proc.wait)
        self.addCleanup(self.proc.kill)

    def resize(self, rows, cols):
        fcntl.ioctl(self.slave, termios.TIOCSWINSZ, struct.pack("HHHH", rows, cols, 0, 0))

    def read(self):
        if select.select([self.master], [], [], 0.05)[0]:
            self.output += os.read(self.master, 65536)
            return True
        return False

    def see(self, *texts, since=0):
        deadline = time.monotonic() + 10
        while not all(t.encode() in self.output[since:] for t in texts):
            if time.monotonic() > deadline:
                self.fail(f"{texts} not in {self.output[since:][-2000:]!r}")
            self.read()

    def press(self, keys, *texts):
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
        self.assertEqual(termios.tcgetattr(self.slave), self.tty)
        rest = OWN_ESCAPES.sub(b"", self.output)
        for bad in (b"\x1b", b"\x07", b"\xc2\x9b"):
            self.assertNotIn(bad, rest)

    def test_browse_forum_thread_and_pages(self):
        self.start()
        self.see("Comunidad", "Foro Libre (7)")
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
        self.press(b"q", "Foro Libre (7)")
        os.write(self.master, b"q")
        self.finish()

    def test_body_cannot_forge_a_post_header(self):
        self.start()
        self.see("Foro Libre")
        self.press(b"/", "Buscar: ")
        self.press(b"falsa\r", "Falsa")
        self.press(b"\r", "#0 alice", "\x1b[2K --- 99 #5 admin", "\x1b[2K --- #5 admin")
        os.write(self.master, b"qqq")
        self.finish()

    def test_search_help_and_resize(self):
        self.start()
        self.see("Foro Libre")
        self.press(b"?", "AvPág")
        self.press(b"?", "? ayuda")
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

    def test_private_screens(self):
        self.start("good-key")
        self.see("Foro Libre")
        self.press(UP + UP + UP + b"\r", "reply Normal /hilos/10")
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
        self.press(UP + UP + UP + b"\r", "Se necesita una clave API. Ejecuta: fcuba login")
        self.press(b"b" + DOWN + b"\r", "Se necesita una clave API. Ejecuta: fcuba login")
        os.write(self.master, b"qq")
        self.finish()

    def test_revoked_key(self):
        self.start("revoked")
        self.see(EXPIRED.strip())
        os.write(self.master, b"q")
        self.finish()

    def test_signals_at_the_key_prompt_restore_echo(self):
        for number in (signal.SIGINT, signal.SIGTERM):
            self.start(command="login")
            deadline = time.monotonic() + 10
            while termios.tcgetattr(self.slave)[3] & termios.ECHO and time.monotonic() < deadline:
                self.read()
            self.see("Clave API: ")
            self.proc.send_signal(number)
            self.assertEqual(self.proc.wait(10), -number)
            self.assertEqual(termios.tcgetattr(self.slave), self.tty)

    def test_signals_restore_the_terminal(self):
        for number in (signal.SIGINT, signal.SIGTERM):
            self.start()
            self.see("Foro Libre")
            self.proc.send_signal(number)
            self.finish(-number)


def main():
    server = mock_server.start()
    threading.Thread(target=server.serve_forever, daemon=True).start()
    Cli.base = f"http://127.0.0.1:{server.server_port}"
    unit = subprocess.run([os.path.join(BUILD, "test_unit")], timeout=60,
                          env=dict(os.environ, FCUBA_BASE_URL=Cli.base))
    cli = unittest.main(argv=sys.argv[:1], exit=False).result
    server.shutdown()
    return 0 if unit.returncode == 0 and cli.wasSuccessful() else 1


if __name__ == "__main__":
    sys.exit(main())
