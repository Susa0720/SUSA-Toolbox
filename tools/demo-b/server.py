import http.server
import os
import socketserver
import sys

NAME = "工具B"
ACCENT = "#3fb950"

PAGE = """<!DOCTYPE html>
<html lang="zh-CN">
<head>
<meta charset="utf-8">
<title>工具B</title>
<style>
  html,body{margin:0;height:100%;background:transparent}
  #app{width:100%;height:100%;box-sizing:border-box;padding:22px 26px;
       display:flex;flex-direction:column;gap:16px;
       font:13px/1.65 "Microsoft YaHei UI","Microsoft YaHei",sans-serif;color:inherit}
  h1{font-size:16px;margin:0;font-weight:600;color:#3fb950}
  .card{background:rgba(128,128,128,.13);border-radius:10px;padding:16px 18px;
        max-width:470px;box-shadow:inset 0 0 0 1px rgba(128,128,128,.28)}
  .k{opacity:.62;font-size:12px}
  .big{font-size:44px;font-weight:700;letter-spacing:1px;color:#3fb950;
       font-variant-numeric:tabular-nums;line-height:1.15}
  .row{display:flex;gap:22px;align-items:baseline}
</style>
</head>
<body>
<div id="app">
  <h1>工具B</h1>
  <div class="card">
    <div class="k">示例工具 工具B：一个真正的本地进程，不是占位图。</div>
    <div class="row" style="margin-top:10px">
      <div class="big" id="tick">0</div>
      <div class="k">秒<br>进程活着，数字就会涨</div>
    </div>
    <div class="k" style="margin-top:10px">pid {{PID}}</div>
  </div>
</div>
<script>
  var n = 0, el = document.getElementById('tick');
  setInterval(function () { el.textContent = ++n; }, 1000);
</script>
</body>
</html>
"""


class Handler(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        body = (PAGE.replace("工具B", NAME)
                    .replace("#3fb950", ACCENT)
                    .replace("{{PID}}", str(os.getpid()))).encode("utf-8")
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