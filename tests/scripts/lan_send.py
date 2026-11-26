import socket, time
s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM, socket.IPPROTO_UDP)
s.setsockopt(socket.IPPROTO_IP, socket.IP_MULTICAST_TTL, 1)
s.setsockopt(socket.IPPROTO_IP, socket.IP_MULTICAST_LOOP, 1)
for i in range(60):
    s.sendto(b"[MOTD]Player - LAN Test World[/MOTD][AD]51234[/AD]", ("224.0.2.60", 4445))
    time.sleep(0.5)
