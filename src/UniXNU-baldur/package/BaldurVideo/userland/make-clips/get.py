# SPDX-License-Identifier: BSD-2-Clause-Patent
import http.server, sys, threading
# serves make.html on localhost and takes the result as a POST
class H(http.server.BaseHTTPRequestHandler):
    def do_GET(s):
        b=open('make.html','rb').read().replace(b"document.getElementById('out').textContent = JSON.stringify(out); document.title = 'done';", b"await fetch('/result', {method: 'POST', body: JSON.stringify(out)});")
        s.send_response(200); s.send_header('Content-Type','text/html'); s.end_headers(); s.wfile.write(b)
    def do_POST(s):
        n=int(s.headers['Content-Length']); open('clips.json','wb').write(s.rfile.read(n)); s.send_response(200); s.end_headers(); threading.Thread(target=s.server.shutdown).start()
    def log_message(s,*a): pass
http.server.HTTPServer(('127.0.0.1',8937),H).serve_forever()
