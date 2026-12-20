import http.server
import socketserver


class LoopbackServer(http.server.ThreadingHTTPServer):
    # HTTPServer.server_bind calls getfqdn for each listener. Avoid waiting
    # for reverse DNS on CI hosts, especially with dozens of proxy fixtures.
    def server_bind(self):
        socketserver.TCPServer.server_bind(self)
        self.server_name, self.server_port = self.server_address[:2]
