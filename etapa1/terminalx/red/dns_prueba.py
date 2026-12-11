"""Resolvedor DNS mínimo para la prueba de red de Terminal-X: responde a toda
consulta A con 10.0.2.2 y toda AAAA con fd00::2 (el anfitrión visto desde el
invitado, por IPv4 o IPv6). Escucha en UDP y en TCP (mensajes con su largo
delante, RFC 1035 4.2.2). Uso: PUERTO."""
import socket, struct, sys, threading

def respuesta(q):
    i = 12
    while q[i]:
        i += q[i] + 1
    question = q[12:i + 5]
    qtype = struct.unpack('>H', q[i + 1:i + 3])[0]
    if qtype == 1:
        answers = b'\xc0\x0c' + struct.pack('>HHIH', 1, 1, 60, 4) + bytes([10, 0, 2, 2])
    elif qtype == 28:
        answers = b'\xc0\x0c' + struct.pack('>HHIH', 28, 1, 60, 16) + bytes([0xfd] + [0] * 14 + [2])
    else:
        answers = b''
    return q[:2] + b'\x81\x80' + struct.pack('>HHHH', 1, 1 if answers else 0, 0, 0) + question + answers

def tcp():
    t = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    t.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    t.bind(('127.0.0.1', int(sys.argv[1])))
    t.listen(8)
    while True:
        c, _ = t.accept()
        with c:
            largo = c.recv(2)
            if len(largo) == 2:
                q = b''
                while len(q) < struct.unpack('>H', largo)[0]:
                    parte = c.recv(512)
                    if not parte:
                        break
                    q += parte
                r = respuesta(q)
                c.sendall(struct.pack('>H', len(r)) + r)

threading.Thread(target=tcp, daemon=True).start()
s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
s.bind(('127.0.0.1', int(sys.argv[1])))
while True:
    q, addr = s.recvfrom(512)
    s.sendto(respuesta(q), addr)
