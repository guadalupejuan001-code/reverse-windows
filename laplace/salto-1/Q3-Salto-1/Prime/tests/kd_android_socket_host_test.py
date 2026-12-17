"""Host Linux AF_UNIX semantics used by KernelDebugBridge.close and its saturated UART wait."""
import errno
import os
import select
import socket
import threading
import unittest


class KernelDebugSocketTest(unittest.TestCase):
    def test_full_uart_leaves_socket_data_unread_until_disconnect(self):
        receiver, sender = socket.socketpair(socket.AF_UNIX)
        with receiver, sender:
            sender.sendall(b"input still waiting for UART space")
            poller = select.poll()
            poller.register(receiver.fileno(), 0)
            self.assertEqual(poller.poll(10), [])
            sender.close()
            flags = dict(poller.poll(500))[receiver.fileno()]
            self.assertTrue(flags & select.POLLHUP)
            # A raw read would still return payload, hiding the close from a saturated receiver.
            self.assertEqual(receiver.recv(5, socket.MSG_PEEK), b"input")

    def test_shutdown_releases_blocked_receive(self):
        receiver, sender = socket.socketpair(socket.AF_UNIX)
        with receiver, sender:
            ready = threading.Event()
            result = []
            def receive():
                ready.set()
                result.append(receiver.recv(1))
            thread = threading.Thread(target=receive, daemon=True)
            thread.start()
            self.assertTrue(ready.wait(1))
            receiver.shutdown(socket.SHUT_RDWR)
            thread.join(1)
            self.assertFalse(thread.is_alive())
            self.assertEqual(result, [b""])

    def test_shutdown_unblocks_accept_and_releases_abstract_name(self):
        name = b"\0reverse_kd_test_" + str(os.getpid()).encode()
        try:
            server = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        except PermissionError as error:
            self.skipTest(f"socket(AF_UNIX, SOCK_STREAM) bloqueado: {error}")
        with server as listener:
            listener.bind(name)
            listener.listen(1)
            ready = threading.Event()
            result = []
            def accept():
                ready.set()
                try:
                    client, _ = listener.accept()
                    client.close()
                except OSError as error:
                    result.append(error.errno)
            thread = threading.Thread(target=accept, daemon=True)
            thread.start()
            self.assertTrue(ready.wait(1))
            listener.shutdown(socket.SHUT_RDWR)
            thread.join(1)
            self.assertFalse(thread.is_alive())
            self.assertEqual(result, [errno.EINVAL])
        with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as replacement:
            replacement.bind(name)


if __name__ == "__main__":
    unittest.main(verbosity=2)
