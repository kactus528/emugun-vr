#include "net.h"
#include <algorithm>
#include <arpa/inet.h>
#include <chrono>
#include <cstring>
#include <fcntl.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <sys/socket.h>
#include <unistd.h>

namespace net {

static constexpr uint32_t kMagic = 0x31564745;  // "EGV1"

WireGun WireGun::from(const GunState& g) {
    WireGun w;
    w.x = g.x;
    w.y = g.y;
    w.flags = (g.offscreen ? 1 : 0) | (g.trigger ? 2 : 0) | (g.reload ? 4 : 0) | (g.auxA ? 8 : 0) |
              (g.auxB ? 16 : 0) | (g.start ? 32 : 0);
    w.pad = g.pad;
    return w;
}

GunState WireGun::to() const {
    GunState g;
    g.x = x;
    g.y = y;
    g.offscreen = flags & 1;
    g.trigger = flags & 2;
    g.reload = flags & 4;
    g.auxA = flags & 8;
    g.auxB = flags & 16;
    g.start = flags & 32;
    g.pad = pad;
    return g;
}

uint64_t nowMicros() {
    return (uint64_t)std::chrono::duration_cast<std::chrono::microseconds>(
               std::chrono::steady_clock::now().time_since_epoch()).count();
}

static int makeSocket(uint16_t port, std::string& err) {
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) { err = "couldn't create a network socket"; return -1; }
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    a.sin_port = htons(port);
    if (bind(fd, (sockaddr*)&a, sizeof(a)) != 0) {
        err = port ? "port " + std::to_string(port) + " is busy" : "couldn't open a network port";
        ::close(fd);
        return -1;
    }
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK);
    return fd;
}

bool Link::host(uint16_t port, std::string& err) {
    close();
    fd_ = makeSocket(port, err);
    if (fd_ < 0) return false;
    role_ = Role::Host;
    return true;
}

bool Link::join(const std::string& ip, uint16_t port, std::string& err) {
    close();
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(port);
    if (inet_pton(AF_INET, ip.c_str(), &a.sin_addr) != 1) {
        err = "'" + ip + "' isn't a valid address";
        return false;
    }
    fd_ = makeSocket(0, err);
    if (fd_ < 0) return false;
    peer_ = a;
    peerSet_ = true;
    role_ = Role::Guest;
    return true;
}

void Link::close() {
    if (fd_ >= 0) {
        if (peerSet_) send(simple(Msg::Bye));
        ::close(fd_);
    }
    fd_ = -1;
    peerSet_ = false;
    role_ = Role::None;
}

void Link::send(const std::vector<uint8_t>& pkt) {
    if (fd_ < 0 || !peerSet_) return;
    sendto(fd_, pkt.data(), pkt.size(), 0, (const sockaddr*)&peer_, sizeof(peer_));
}

bool Link::recv(std::vector<uint8_t>& pkt) {
    if (fd_ < 0) return false;
    pkt.resize(1500);
    sockaddr_in from{};
    socklen_t fl = sizeof(from);
    ssize_t n = recvfrom(fd_, pkt.data(), pkt.size(), 0, (sockaddr*)&from, &fl);
    if (n <= 0) return false;
    pkt.resize((size_t)n);
    if (n < 5) return true;
    uint32_t magic;
    std::memcpy(&magic, pkt.data(), 4);
    if (magic != kMagic) { pkt.clear(); return true; }
    if (role_ == Role::Host) {
        // The host talks to whoever said hello first; ignore strangers after that.
        if (!peerSet_ && pkt[4] == (uint8_t)Msg::Hello) {
            peer_ = from;
            peerSet_ = true;
        } else if (!peerSet_ || from.sin_addr.s_addr != peer_.sin_addr.s_addr || from.sin_port != peer_.sin_port) {
            pkt.clear();
        }
    }
    return true;
}

// ---- packets ---------------------------------------------------------------

namespace {
struct Writer {
    std::vector<uint8_t> b;
    explicit Writer(Msg m) {
        put(kMagic);
        put((uint8_t)m);
    }
    template <typename T> void put(T v) {
        size_t o = b.size();
        b.resize(o + sizeof(T));
        std::memcpy(&b[o], &v, sizeof(T));
    }
    void str(const std::string& s) {
        size_t n = std::min<size_t>(s.size(), 255);
        put((uint8_t)n);
        b.insert(b.end(), s.begin(), s.begin() + n);
    }
};
}  // namespace

std::vector<uint8_t> Link::simple(Msg m) {
    Writer w(m);
    if (m == Msg::Hello) w.put(kProto);
    return w.b;
}

std::vector<uint8_t> Link::start(const StartInfo& s) {
    Writer w(Msg::Start);
    w.put(s.session);
    w.put(s.delay);
    w.put(s.gameHash);
    w.put(s.gameSize);
    w.str(s.core);
    w.str(s.title);
    return w.b;
}

std::vector<uint8_t> Link::ready(uint32_t session) {
    Writer w(Msg::Ready);
    w.put(session);
    return w.b;
}

std::vector<uint8_t> Link::reject(const std::string& reason) {
    Writer w(Msg::Reject);
    w.str(reason);
    return w.b;
}

std::vector<uint8_t> Link::input(uint32_t session, uint32_t first, const std::vector<WireGun>& g) {
    Writer w(Msg::Input);
    w.put(session);
    w.put(first);
    w.put((uint8_t)g.size());
    for (auto& x : g) {
        w.put(x.x);
        w.put(x.y);
        w.put(x.flags);
        w.put(x.pad);
    }
    return w.b;
}

std::vector<uint8_t> Link::checksum(uint32_t session, uint32_t frame, uint64_t hash) {
    Writer w(Msg::Checksum);
    w.put(session);
    w.put(frame);
    w.put(hash);
    return w.b;
}

std::vector<uint8_t> Link::ping(Msg m, uint64_t t) {
    Writer w(m);
    w.put(t);
    return w.b;
}

uint8_t parse(const std::vector<uint8_t>& pkt, Reader& r) {
    if (pkt.size() < 5) return 0;
    uint32_t magic;
    std::memcpy(&magic, pkt.data(), 4);
    if (magic != kMagic) return 0;
    r.p = pkt.data() + 5;
    r.end = pkt.data() + pkt.size();
    r.ok = true;
    return pkt[4];
}

std::vector<std::string> localAddresses() {
    std::vector<std::string> out;
    ifaddrs* list = nullptr;
    if (getifaddrs(&list) != 0) return out;
    for (ifaddrs* i = list; i; i = i->ifa_next) {
        if (!i->ifa_addr || i->ifa_addr->sa_family != AF_INET) continue;
        if (i->ifa_flags & IFF_LOOPBACK) continue;
        char buf[INET_ADDRSTRLEN];
        inet_ntop(AF_INET, &((sockaddr_in*)i->ifa_addr)->sin_addr, buf, sizeof(buf));
        out.push_back(buf);
    }
    freeifaddrs(list);
    return out;
}

}  // namespace net
