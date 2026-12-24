#!/usr/bin/env python3
"""Serves a game's Web build on this computer, with the headers browsers ask for before they allow threads.

    python scripts/serve_web.py <Builds/Web/Game> [port]      then open http://localhost:8000

--no-threads leaves the headers out, as many web hosts do: the page then plays the build without threads.
For trying a build only, not for players (docs/manual/en/10-graphics-hardware.md, "In a browser").
"""
import argparse
import functools
import http.server


class Handler(http.server.SimpleHTTPRequestHandler):
    extensions_map = {**http.server.SimpleHTTPRequestHandler.extensions_map, ".js": "text/javascript", ".wasm": "application/wasm"}
    isolated = True

    def end_headers(self):
        if self.isolated:
            self.send_header("Cross-Origin-Opener-Policy", "same-origin")
            self.send_header("Cross-Origin-Embedder-Policy", "require-corp")
        self.send_header("Cache-Control", "no-cache")  # a new build is seen at once
        super().end_headers()


def main():
    parser = argparse.ArgumentParser(description="Serves a game's Web build on this computer.")
    parser.add_argument("folder")
    parser.add_argument("port", nargs="?", type=int, default=8000)
    parser.add_argument("--no-threads", action="store_true", help="without the headers that allow threads")
    args = parser.parse_args()
    Handler.isolated = not args.no_threads
    server = http.server.ThreadingHTTPServer(("127.0.0.1", args.port), functools.partial(Handler, directory=args.folder))
    print(f"http://localhost:{args.port}  (Ctrl+C stops it)")
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        pass


if __name__ == "__main__":
    main()
