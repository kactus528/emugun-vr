// Online play transport, ZSNES-netplay style: both players run the same emulator on the
// same game, and only each frame's gun input crosses the network (UDP).
#pragma once
#include "input_frame.h"
#include <cstdint>
#include <netinet/in.h>
#include <string>
#include <vector>

namespace net {

constexpr uint16_t kPort = 7845;
constexpr uint16_t kProto = 2;  // 2: gamepad buttons in input packets

// One player's gun for one frame, packed for the wire.
struct WireGun {
    int16_t x = 0, y = 0;
    uint8_t flags = 1;  // bit0 offscreen, 1 trigger, 2 reload, 3 A, 4 B, 5 start
    uint16_t pad = 0;   // gamepad buttons
    static WireGun from(const GunState& g);
    GunState to() const;
};

struct StartInfo {
    uint32_t session = 0;
    uint8_t delay = 3;
    uint64_t gameHash = 0, gameSize = 0;
    std::string core, title;
};

enum class Msg : uint8_t { Hello = 1, Welcome, Start, Ready, Reject, Input, Checksum, Ping, Pong, Bye };

class Link {
public:
    enum class Role { None, Host, Guest };

    ~Link() { close(); }
    bool host(uint16_t port, std::string& err);
    bool join(const std::string& ip, uint16_t port, std::string& err);
    void close();
    bool open() const { return fd_ >= 0; }
    bool hasPeer() const { return peerSet_; }
    Role role() const { return role_; }

    // Raw send/receive of one datagram to/from the peer.
    void send(const std::vector<uint8_t>& pkt);
    bool recv(std::vector<uint8_t>& pkt);  // non-blocking; also learns the peer (host side)

    // Packet builders
    static std::vector<uint8_t> simple(Msg m);
    static std::vector<uint8_t> start(const StartInfo& s);
    static std::vector<uint8_t> ready(uint32_t session);
    static std::vector<uint8_t> reject(const std::string& reason);
    static std::vector<uint8_t> input(uint32_t session, uint32_t first, const std::vector<WireGun>& g);
    static std::vector<uint8_t> checksum(uint32_t session, uint32_t frame, uint64_t hash);
    static std::vector<uint8_t> ping(Msg m, uint64_t t);

private:
    int fd_ = -1;
    Role role_ = Role::None;
    sockaddr_in peer_{};
    bool peerSet_ = false;
};

// Reader over a received packet (after the magic + type header).
struct Reader {
    const uint8_t* p;
    const uint8_t* end;
    bool ok = true;
    template <typename T> T get() {
        T v{};
        if (end - p < (long)sizeof(T)) { ok = false; return v; }
        __builtin_memcpy(&v, p, sizeof(T));
        p += sizeof(T);
        return v;
    }
    std::string str() {
        uint8_t n = get<uint8_t>();
        if (!ok || end - p < n) { ok = false; return {}; }
        std::string s((const char*)p, n);
        p += n;
        return s;
    }
};

// Returns the message type, filling r for the payload; 0 if not ours.
uint8_t parse(const std::vector<uint8_t>& pkt, Reader& r);

std::vector<std::string> localAddresses();
uint64_t nowMicros();

}  // namespace net
