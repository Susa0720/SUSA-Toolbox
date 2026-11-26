#!/usr/bin/env python3
"""示例工具服务：绑定随机端口，打印 PORT=，把同目录的 index.html 原样返回。"""
import http.server
import os
import socketserver
import sys

ROOT = os.path.dirname(os.path.abspath(__file__))
INDEX = os.path.join(ROOT, "index.html")


class Handler(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        try:
            with open(INDEX, "rb") as f:
                body = f.read()
        except OSError:
            self.send_error(404, "index.html missing")
            return
        self.send_response(200)
        self.send_header("Content-Type", "text/html; charset=utf-8")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, *args):
        pass


with socketserver.TCPServer(("127.0.0.1", 0), Handler) as httpd:
    print("PORT=" + str(httpd.server_address[1]), flush=True)
    try:
        httpd.serve_forever()
    except KeyboardInterrupt:
        sys.exit(0)
