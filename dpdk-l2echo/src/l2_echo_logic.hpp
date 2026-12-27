#ifndef L2_ECHO_LOGIC_HPP
#define L2_ECHO_LOGIC_HPP

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <utility>
#include <vector>

namespace l2echo {

constexpr std::size_t kMacAddrLen = 6;
constexpr std::size_t kEthHdrLen = 14;

struct QueueConfig {
    std::uint16_t nb_rx_queues;
    std::uint16_t nb_tx_queues;
    bool clamped;
};

inline bool has_valid_eth_header(std::size_t frame_len) noexcept
{
    return frame_len >= kEthHdrLen;
}

// Rewrites an Ethernet II header in place for L2 echo:
//   dst_addr (bytes 0..5)  <- original src_addr (bytes 6..11)
//   src_addr (bytes 6..11) <- my_mac
//   ether_type (bytes 12..13) and payload remain unchanged.
// Returns false without modifying frame on null input or short frames.
inline bool rewrite_eth_macs(std::uint8_t *frame,
                             std::size_t frame_len,
                             const std::uint8_t my_mac[kMacAddrLen]) noexcept
{
    if (frame == nullptr || my_mac == nullptr || !has_valid_eth_header(frame_len)) {
        return false;
    }

    std::uint8_t orig_src[kMacAddrLen];
    std::memcpy(orig_src, frame + kMacAddrLen, kMacAddrLen);
    std::memcpy(frame + kMacAddrLen, my_mac, kMacAddrLen);
    std::memcpy(frame, orig_src, kMacAddrLen);
    return true;
}

// Computes symmetric Rx/Tx queue counts clamped to NIC limits.
inline QueueConfig clamp_queue_counts(std::uint16_t requested_lcores,
                                      std::uint16_t max_rx_queues,
                                      std::uint16_t max_tx_queues) noexcept
{
    const std::uint16_t device_limit = std::min(max_rx_queues, max_tx_queues);
    const std::uint16_t count = std::min(requested_lcores, device_limit);
    return QueueConfig{count, count, count < requested_lcores};
}

// Masks desired RSS hash flags with the device's advertised RSS offloads.
inline std::uint64_t mask_rss_offloads(std::uint64_t desired_rss_hf,
                                       std::uint64_t supported_rss_offloads) noexcept
{
    return desired_rss_hf & supported_rss_offloads;
}

// Maps enabled lcore IDs (including non-zero-based or sparse masks)
// to dense queue indices 0..nb_queues-1.
class LcoreQueueMap {
public:
    LcoreQueueMap() = default;

    static LcoreQueueMap build(const std::vector<std::uint32_t> &enabled_lcores,
                               std::uint16_t max_queues)
    {
        LcoreQueueMap map;
        std::uint16_t next_queue = 0;
        for (std::uint32_t lcore_id : enabled_lcores) {
            if (next_queue >= max_queues) {
                break;
            }
            if (map.queue_for(lcore_id).has_value()) {
                continue;
            }
            map.entries_.emplace_back(lcore_id, next_queue);
            ++next_queue;
        }
        return map;
    }

    std::optional<std::uint16_t> queue_for(std::uint32_t lcore_id) const noexcept
    {
        for (const auto &entry : entries_) {
            if (entry.first == lcore_id) {
                return entry.second;
            }
        }
        return std::nullopt;
    }

    std::uint16_t assigned_count() const noexcept
    {
        return static_cast<std::uint16_t>(entries_.size());
    }

private:
    std::vector<std::pair<std::uint32_t, std::uint16_t>> entries_;
};

} // namespace l2echo

#endif // L2_ECHO_LOGIC_HPP
