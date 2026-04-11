#include "multicast_receiver.hpp"

#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <unistd.h>
#include <cstring>
#include <cstdio>
#include <cerrno>
#include <stdexcept>

MulticastReceiver::MulticastReceiver(Config cfg,
                                     GapDetector& gap_detector,
                                     UpdateCallback on_update)
    : cfg_(std::move(cfg))
    , gap_detector_(gap_detector)
    , on_update_(std::move(on_update))
{}

MulticastReceiver::~MulticastReceiver() {
    stop();
}

void MulticastReceiver::start() {
    if (!open_socket())
        throw std::runtime_error("MulticastReceiver: failed to open socket");

    running_.store(true, std::memory_order_release);
    thread_ = std::thread(&MulticastReceiver::recv_loop, this);
}

void MulticastReceiver::stop() {
    running_.store(false, std::memory_order_release);
    close_socket();
    if (thread_.joinable()) thread_.join();
}

bool MulticastReceiver::open_socket() {
    sock_ = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock_ < 0) {
        std::perror("socket");
        return false;
    }

    // Reuse address so multiple listeners can bind the same port
    int opt = 1;
    if (::setsockopt(sock_, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt)) < 0)
        std::perror("SO_REUSEADDR (non-fatal)");

#ifdef SO_REUSEPORT
    if (::setsockopt(sock_, SOL_SOCKET, SO_REUSEPORT, &opt, sizeof(opt)) < 0)
        std::perror("SO_REUSEPORT (non-fatal)");
#endif

    // Enlarge kernel receive buffer to absorb burst
    int bufsize = 16 * 1024 * 1024;
    if (::setsockopt(sock_, SOL_SOCKET, SO_RCVBUF, &bufsize, sizeof(bufsize)) < 0)
        std::perror("SO_RCVBUF (non-fatal)");

    // Bind to INADDR_ANY:port
    struct sockaddr_in addr{};
    addr.sin_family      = AF_INET;
    addr.sin_port        = htons(cfg_.port);
    addr.sin_addr.s_addr = INADDR_ANY;

    if (::bind(sock_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0) {
        std::perror("bind");
        ::close(sock_);
        sock_ = -1;
        return false;
    }

    // Join the multicast group on the specified interface
    struct ip_mreq mreq{};
    mreq.imr_multiaddr.s_addr = ::inet_addr(cfg_.group_addr.c_str());
    mreq.imr_interface.s_addr = ::inet_addr(cfg_.iface_addr.c_str());

    if (::setsockopt(sock_, IPPROTO_IP, IP_ADD_MEMBERSHIP, &mreq, sizeof(mreq)) < 0) {
        std::perror("IP_ADD_MEMBERSHIP");
        // Non-fatal: loopback multicast still works without this on some systems
    }

    // Disable multicast loopback (we don't want our own simulator's datagrams
    // if we're also running the sender on the same host in loopback mode)
    int loop = 0;
    ::setsockopt(sock_, IPPROTO_IP, IP_MULTICAST_LOOP, &loop, sizeof(loop));

    std::printf("[MulticastReceiver] Joined %s:%u\n",
                cfg_.group_addr.c_str(), cfg_.port);
    return true;
}

void MulticastReceiver::close_socket() {
    if (sock_ >= 0) {
        ::close(sock_);
        sock_ = -1;
    }
}

void MulticastReceiver::recv_loop() {
    alignas(64) uint8_t buf[MAX_UDP_PAYLOAD];

    while (running_.load(std::memory_order_acquire)) {
        const ssize_t n = ::recvfrom(sock_, buf, sizeof(buf), 0, nullptr, nullptr);
        if (n <= 0) {
            if (errno == EBADF || errno == EINVAL) break;   // socket closed
            continue;
        }

        const uint64_t recv_ts = now_ns();  // stamp immediately after syscall returns
        ++packets_rx_;
        bytes_rx_ += static_cast<uint64_t>(n);

        parse_packet(buf, static_cast<size_t>(n), recv_ts);
    }
}

void MulticastReceiver::parse_packet(const uint8_t* buf, size_t len,
                                     uint64_t recv_ts) {
    // Minimum: PacketHeader + SBEHeader
    constexpr size_t MIN_PKT = sizeof(PacketHeader) + sizeof(SBEHeader);
    if (len < MIN_PKT) { ++parse_errs_; return; }

    const auto* pkt_hdr = reinterpret_cast<const PacketHeader*>(buf);
    const auto* sbe_hdr = reinterpret_cast<const SBEHeader*>(buf + sizeof(PacketHeader));

    // Check gap / duplicate
    const auto gap_status = gap_detector_.process(cfg_.channel_id, pkt_hdr->msg_seq_num);
    if (gap_status == GapDetector::Status::Duplicate) return;

    if (gap_status == GapDetector::Status::Gap) {
        std::printf("[Recv] GAP on channel %u: expected %u got %u\n",
                    cfg_.channel_id,
                    pkt_hdr->msg_seq_num - 1,   // rough display
                    pkt_hdr->msg_seq_num);
    }

    if (sbe_hdr->template_id != TMPL_INCREMENTAL_REFRESH) return;  // skip non-book msgs

    const size_t msg_offset = sizeof(PacketHeader) + sizeof(SBEHeader);
    if (len < msg_offset + sizeof(IncrementalRefreshMsg)) { ++parse_errs_; return; }

    const auto* msg = reinterpret_cast<const IncrementalRefreshMsg*>(buf + msg_offset);
    const size_t entry_offset = msg_offset + sizeof(IncrementalRefreshMsg);

    for (uint8_t i = 0; i < msg->num_entries; ++i) {
        const size_t off = entry_offset + i * sizeof(MDIncrementalEntry);
        if (off + sizeof(MDIncrementalEntry) > len) { ++parse_errs_; break; }

        const auto* e = reinterpret_cast<const MDIncrementalEntry*>(buf + off);

        MDUpdate upd{};
        upd.transact_time = msg->transact_time;
        upd.price         = e->md_entry_px;
        upd.qty           = e->md_entry_size;
        upd.rpt_seq       = e->rpt_seq;
        upd.num_orders    = e->number_of_orders;
        upd.price_level   = e->md_price_level;
        upd.action        = e->update_action;
        upd.entry_type    = e->entry_type;

        on_update_(e->security_id, upd, recv_ts, pkt_hdr->msg_seq_num);
    }
}
