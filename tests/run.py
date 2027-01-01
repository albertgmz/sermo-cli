#!/usr/bin/env python3
"""Runs the C unit tests and the CLI tests against the mock server (no network)."""
import os
import stat
import subprocess
import sys
import tempfile
import threading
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

    def test_tui_not_yet(self):
        for args in ([], ["tui"]):
            self.assertEqual(self.run_cli(*args), (1, "", "TUI no implementada\n"))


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
