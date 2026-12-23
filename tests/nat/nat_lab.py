#!/usr/bin/env python3
"""Host co-op through routers, simulated (docs/design/network-security.md, section 6.4).

    sudo python3 tests/nat/nat_lab.py build/linux-release/bin/MultiEngineRendezvous [scenario ...] [--log DIR]

Each scenario is a small internet of Linux network namespaces: the rendezvous service, a router with NAT and a
firewall in front of the host, another in front of the guest. The connection test of MultiEngineRendezvous
(--test-host, --test-join) runs on both sides over the transport games use, and the path it took is compared with the
one those routers allow. Needs root, iproute2 and nftables (Linux only). All scenarios run
at once and take about half a minute (.github/workflows/ci.yml runs them).
"""
import argparse
import concurrent.futures
import os
import pathlib
import re
import shutil
import signal
import subprocess
import sys
import time

# Routers:
#   cone       the usual home router: keeps the port, lets only answers in
#   symmetric  another random port for every destination (some firewalls and carrier-grade NATs)
#   fullcone   forwards everything that comes to the player's machine
#   forwarded  the host's port 7777 forwarded by hand
#   natpmp     symmetric, but forwards a port when the game asks for it (NAT-PMP)
#   upnp       the same with UPnP. The host also has a VPN that multicast goes to by default, and another device in its
#              network answers the search first, with an address nobody can reach
# loss: percent of packets each router drops, in each direction. delay: ms each router adds to what it sends.
# v6: which sides have IPv6, "s" (service), "h" (host), "g" (guest). v4: the same for IPv4 (default all).
SCENARIOS = {
    "cone-cone": dict(host="cone", guest="cone", expect="direct4"),
    "symmetric-cone": dict(host="symmetric", guest="cone", expect="relay4"),
    "cone-symmetric": dict(host="cone", guest="symmetric", expect="relay4"),
    "symmetric-symmetric": dict(host="symmetric", guest="symmetric", expect="relay4"),
    "forwarded-symmetric": dict(host="forwarded", guest="symmetric", expect="direct4"),
    "natpmp-cone": dict(host="natpmp", guest="cone", expect="direct4"),
    "upnp-cone": dict(host="upnp", guest="cone", expect="direct4"),
    "symmetric-fullcone": dict(host="symmetric", guest="fullcone", expect="direct4"),
    "same-lan": dict(host="symmetric", guest=None, expect="direct4"),
    "dual-stack": dict(host="symmetric", guest="symmetric", v6="shg", expect="direct6"),
    "ipv6-guest": dict(host="cone", guest="cone", v6="shg", v4="sh", expect="direct6"),
    "ipv6-only": dict(host="cone", guest="cone", v6="shg", v4="", expect="direct6"),
    "ipv6-guest-ipv4-host": dict(host="cone", guest="cone", v6="sg", v4="sh", expect="relay6"),
    "ipv4-service": dict(host="symmetric", guest="symmetric", v6="hg", expect="direct6"),
    "ipv6-broken": dict(host="cone", guest="cone", v6="shg", broken6=True, expect="direct4"),
    "lossy": dict(host="cone", guest="cone", loss=3, expect="direct4"),
    "slow": dict(host="cone", guest="cone", delay=350, expect="direct4"),
}

HAS_IPV6 = os.path.exists("/proc/sys/net/ipv6")


def missing(spec):
    """What this kernel lacks for a scenario, or None."""
    if spec.get("v6") and not HAS_IPV6:
        return "no IPv6 in this kernel"
    if spec.get("delay") and subprocess.run("ip link add netem0 type dummy && tc qdisc add dev netem0 root netem delay 1ms", shell=True, capture_output=True).returncode:
        return "no netem in this kernel"
    return None


def sh(command):
    done = subprocess.run(command, shell=True, capture_output=True, text=True)
    if done.returncode:
        raise RuntimeError(f"{command}\n{done.stderr}")


NATPMP = r'''
import socket, struct, subprocess, sys
s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM); s.bind(("192.168.1.1", 5351))
while True:
    d, a = s.recvfrom(64)
    if d[1] == 0: s.sendto(struct.pack(">BBHI4B", 0, 128, 0, 1, 203, 0, 113, 1), a)
    if d[1] == 1:
        port, external, life = struct.unpack(">HHI", d[4:12])
        if life: subprocess.run(["nft", "add", "rule", "ip", "nat", "pre", "iifname", "wan", "udp", "dport", str(external), "dnat", "to", f"{a[0]}:{port}"], check=True)
        s.sendto(struct.pack(">BBHIHHI", 0, 129, 0, 1, port, external, life), a)
'''

UPNP = r'''
import http.server, re, socket, socketserver, struct, subprocess, threading, time
class Router(http.server.BaseHTTPRequestHandler):
    def answer(self, body):
        self.send_response(200); self.send_header("Content-Length", str(len(body))); self.end_headers(); self.wfile.write(body.encode())
    def do_GET(self):
        self.answer("<root><service><serviceType>urn:schemas-upnp-org:service:WANIPConnection:1</serviceType><controlURL>/ctl</controlURL></service></root>")
    def do_POST(self):
        body = self.rfile.read(int(self.headers["Content-Length"])).decode()
        value = lambda name: re.search(f"<{name}>(.*?)</{name}>", body)[1]
        if "AddPortMapping" in self.headers["SOAPAction"]:
            subprocess.run(["nft", "add", "rule", "ip", "nat", "pre", "iifname", "wan", "udp", "dport", value("NewExternalPort"),
                            "dnat", "to", value("NewInternalClient") + ":" + value("NewInternalPort")], check=True)
        self.answer("<r><NewExternalIPAddress>203.0.113.1</NewExternalIPAddress></r>")
threading.Thread(target=socketserver.TCPServer(("192.168.1.1", 5000), Router).serve_forever, daemon=True).start()
def bound(ip, port=0):
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM); s.bind((ip, port)); return s
search, router, other = bound("", 1900), bound("192.168.1.1"), bound("192.168.1.9")
search.setsockopt(socket.IPPROTO_IP, socket.IP_ADD_MEMBERSHIP, struct.pack("4s4s", socket.inet_aton("239.255.255.250"), socket.inet_aton("192.168.1.1")))
while True:
    d, a = search.recvfrom(2048)
    other.sendto(b"HTTP/1.1 200 OK\r\nLOCATION: http://192.168.0.1:1900/gatedesc.xml\r\n\r\n", a)
    time.sleep(0.3)
    router.sendto(b"HTTP/1.1 200 OK\r\nLOCATION: http://192.168.1.1:5000/desc.xml\r\n\r\n", a)
'''


class Lab:
    def __init__(self, index, name, program, log):
        self.name, self.program, self.log = f"{name}-{index}", program, log
        self.spec = dict(v4="shg", v6="", loss=0, delay=0, broken6=False) | SCENARIOS[name]
        self.prefix = f"nat{index}"
        self.processes = []

    def ns(self, node):
        return f"{self.prefix}{node}"

    def run(self, node, command):
        sh(f"ip netns exec {self.ns(node)} {command}")

    def start(self, node, *args):
        out = open(self.log / f"{self.name}-{node}.log", "w")
        p = subprocess.Popen(["ip", "netns", "exec", self.ns(node), *args], stdout=out, stderr=subprocess.STDOUT, start_new_session=True)
        self.processes.append(p)
        return p

    def text(self, node):
        return (self.log / f"{self.name}-{node}.log").read_text()

    def link(self, a, port_a, b, port_b):
        sh(f"ip link add {port_a} netns {self.ns(a)} type veth peer name {port_b} netns {self.ns(b)}")
        self.run(a, f"ip link set {port_a} up")
        self.run(b, f"ip link set {port_b} up")

    def node(self, node):
        sh(f"ip netns add {self.ns(node)}")
        self.run(node, "ip link set lo up")
        self.run(node, "sysctl -qw net.ipv4.ip_forward=1")
        if HAS_IPV6:
            self.run(node, "sysctl -qw net.ipv6.conf.all.accept_dad=0 net.ipv6.conf.default.accept_dad=0 net.ipv6.conf.all.forwarding=1")

    def router(self, node, number, kind, players, v4, v6):
        """203.0.113.<number> outside, 192.168.<number>.0/24 and 2001:db8:<number>::/64 inside."""
        self.node(node)
        self.link("net", f"p{number}", node, "wan")
        self.run("net", f"ip link set p{number} master lan")
        self.run(node, "ip link add lan type bridge")
        self.run(node, "ip link set lan up")
        if v4:
            self.run(node, f"ip addr add 203.0.113.{number}/24 dev wan")
            self.run(node, f"ip addr add 192.168.{number}.1/24 dev lan")
        if v6:
            self.run(node, f"ip addr add 2001:db8:ff::{number}/64 dev wan")
            self.run(node, f"ip addr add 2001:db8:{number}::1/64 dev lan")
            for other in (1, 2):
                if other != number:
                    self.run(node, f"ip -6 route add 2001:db8:{other}::/64 via 2001:db8:ff::{other}")
            if self.spec["broken6"]:
                self.run(node, "nft add table ip6 broken")
                self.run(node, "nft 'add chain ip6 broken f { type filter hook forward priority -10; policy drop; }'")
        for i, player in enumerate(players):
            self.node(player)
            self.link(node, f"l{i}", player, "eth")
            self.run(node, f"ip link set l{i} master lan")
            if v4:
                self.run(player, f"ip addr add 192.168.{number}.{2 + i}/24 dev eth")
                self.run(player, f"ip route add default via 192.168.{number}.1")
            if v6:
                self.run(player, f"ip addr add 2001:db8:{number}::{2 + i}/64 dev eth")
                self.run(player, f"ip -6 route add default via 2001:db8:{number}::1")
        # the firewall every home router has, for IPv4 and IPv6: only answers come in from outside
        self.run(node, "nft add table inet fw")
        self.run(node, "nft 'add chain inet fw in { type filter hook input priority 0; policy accept; }'")
        self.run(node, "nft 'add chain inet fw through { type filter hook forward priority 0; policy accept; }'")
        self.run(node, "nft 'add rule inet fw in iifname wan meta l4proto udp ct state new drop'")
        self.run(node, "nft 'add rule inet fw through iifname wan ct state new ct status dnat accept'")
        self.run(node, "nft 'add rule inet fw through iifname wan ct state new drop'")
        self.run(node, "nft add table ip nat")
        self.run(node, "nft 'add chain ip nat pre { type nat hook prerouting priority -100; }'")
        self.run(node, "nft 'add chain ip nat post { type nat hook postrouting priority 100; }'")
        random = " random,fully-random" if kind in ("symmetric", "natpmp", "upnp") else ""
        self.run(node, f"nft 'add rule ip nat post oifname wan masquerade{random}'")
        if kind == "forwarded":
            self.run(node, f"nft 'add rule ip nat pre iifname wan udp dport 7777 dnat to 192.168.{number}.2:7777'")
        if kind == "fullcone":
            self.run(node, f"nft 'add rule ip nat pre iifname wan meta l4proto udp dnat to 192.168.{number}.2'")
        if kind == "natpmp":
            self.start(node, sys.executable, "-c", NATPMP)
        if kind == "upnp":
            self.run(node, "ip addr add 192.168.1.9/24 dev lan")
            self.start(node, sys.executable, "-c", UPNP)
            self.run("host", "ip link add vpn type bridge")
            self.run("host", "ip addr add 10.99.0.2/24 dev vpn")
            self.run("host", "ip link set vpn up")
            self.run("host", "ip route add 224.0.0.0/4 dev vpn")
        if self.spec["loss"]:
            self.run(node, "nft add table inet loss")
            self.run(node, "nft 'add chain inet loss f { type filter hook forward priority -20; policy accept; }'")
            self.run(node, f"nft 'add rule inet loss f numgen random mod 100 < {self.spec['loss']} drop'")
        if self.spec["delay"]:
            self.run(node, f"tc qdisc add dev wan root netem delay {self.spec['delay']}ms")

    def build(self):
        v4, v6 = self.spec["v4"], self.spec["v6"]
        self.node("net")
        self.run("net", "ip link add lan type bridge")
        self.run("net", "ip link set lan up")
        self.node("svc")
        self.link("net", "p0", "svc", "eth")
        self.run("net", "ip link set p0 master lan")
        hosts = ["127.0.0.1 localhost"]
        if "s" in v4:
            self.run("svc", "ip addr add 203.0.113.10/24 dev eth")
            hosts.append("203.0.113.10 rendezvous.test")
        if "s" in v6:
            self.run("svc", "ip addr add 2001:db8:ff::10/64 dev eth")
            for number in (1, 2):
                self.run("svc", f"ip -6 route add 2001:db8:{number}::/64 via 2001:db8:ff::{number}")
            hosts.append("2001:db8:ff::10 rendezvous.test")
        same_lan = self.spec["guest"] is None
        self.router("ra", 1, self.spec["host"], ["host", "guest"] if same_lan else ["host"], "h" in v4, "h" in v6)
        if not same_lan:
            self.router("rb", 2, self.spec["guest"], ["guest"], "g" in v4, "g" in v6)
        for player in ("host", "guest"):
            etc = pathlib.Path("/etc/netns") / self.ns(player)
            etc.mkdir(parents=True, exist_ok=True)
            (etc / "hosts").write_text("\n".join(hosts) + "\n")
        time.sleep(0.3)

    def play(self):
        self.start("svc", self.program, "--port", "7790")
        time.sleep(0.2)
        mapping = [] if self.spec["host"] in ("natpmp", "upnp") else ["--no-port-mapping"]
        self.start("host", self.program, "--test-host", "rendezvous.test", *mapping)
        code = None
        for _ in range(100):
            if code := re.search(r"CODE: (\w+)", self.text("host")):
                break
            time.sleep(0.1)
        if not code:
            return "no code"
        time.sleep({"natpmp": 3.0, "upnp": 6.0}.get(self.spec["host"], 1.5))  # both IP versions registered, the port mapped
        if len(set(re.findall(r"CODE: (\w+)", self.text("host")))) != 1:
            return "several codes"
        try:
            self.start("guest", self.program, "--test-join", "rendezvous.test", code[1], "--seconds", "4").wait(45)
        except subprocess.TimeoutExpired:
            return "timeout"
        log = self.text("guest")
        if "RESULT: connected," not in log:
            return "no connection"
        to, how = re.findall(r"connecting to (\S+) (directly|through the relay)", log)[-1]
        return ("direct" if how == "directly" else "relay") + ("6" if to.startswith("[") else "4")

    def close(self):
        for p in self.processes:
            if p.poll() is None:
                os.killpg(p.pid, signal.SIGTERM)
                p.wait()
        for node in ("net", "svc", "ra", "rb", "host", "guest"):
            subprocess.run(["ip", "netns", "del", self.ns(node)], capture_output=True)
            shutil.rmtree(pathlib.Path("/etc/netns") / self.ns(node), ignore_errors=True)

    def __call__(self):
        try:
            self.build()
            got = self.play()
        except (RuntimeError, OSError) as e:
            got = f"error: {e}"
        finally:
            self.close()
        result = re.search(r"RESULT: (.*)", self.text("guest")) if (self.log / f"{self.name}-guest.log").exists() else None
        return self.name, got, self.spec["expect"], result[1] if result else ""


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("program")
    parser.add_argument("scenarios", nargs="*", metavar="scenario", help=", ".join(SCENARIOS))
    parser.add_argument("--repeat", type=int, default=1, help="play each scenario this many times")
    parser.add_argument("--log", default="/tmp/nat_lab", type=pathlib.Path)
    args = parser.parse_args()
    args.log.mkdir(parents=True, exist_ok=True)
    names = args.scenarios or list(SCENARIOS)
    skipped = {name: why for name in names if (why := missing(SCENARIOS[name]))}
    subprocess.run("ip link del netem0", shell=True, capture_output=True)
    for name, why in skipped.items():
        print(f"skip {name:25} {why}")
    names = [name for name in names if name not in skipped]
    labs = [Lab(i, name, os.path.abspath(args.program), args.log) for i, name in enumerate(names * args.repeat)]
    failed = 0
    with concurrent.futures.ThreadPoolExecutor(max(1, len(labs))) as pool:
        for name, got, expected, result in pool.map(lambda lab: lab(), labs):
            ok = got == expected
            failed += not ok
            print(f"{'ok  ' if ok else 'FAIL'} {name:25} {got:9}" + ("" if ok else f" (expected {expected})") + f"  {result}")
    print(f"{len(labs) - failed} of {len(labs)} scenarios; logs in {args.log}")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
