// 媒体面的明文包格式，以及视频帧的分包和重组。纯逻辑：不碰 socket、不碰时钟，各平台通用。
//
// 所有媒体包在发往 UDP 之前都会再包一层 AEAD（AES-256-GCM，见 net/media_crypto.h）：
//   外层首字节固定为 0xA0（160），明文首字节为 0x80 | 包类型（128..143），
//   两者都落在 RFC 9443 的 128–191（高两位是 10）区间，与 QUIC（64–127、192–255）零重叠（design.md §6.4）。
//
// 视频包 = 16 字节包头 + 负载。多字节字段都是网络字节序（大端）。
//
//   偏移  长度  含义
//   0     1     0x80 | 包类型
//   1     1     标志位（bit0：这一帧是关键帧）
//   2     4     帧序号（发送端从 0 递增，会回绕）
//   6     2     这个包在帧里的序号，从 0 开始
//   8     2     参考距离：这一帧是从"帧序号 − 这个数"那一帧预测来的。关键帧谁也不依赖，填 0。
//   10    4     这一帧的总字节数（一帧有几个包由它算出来）
//   14    2     发送序号：发送端每发一个视频包或冗余包（包括重传的）加一，会回绕。接收端靠它估丢包率。
//
// 冗余包（video_fec，前向纠错）= 16 字节包头 + 一个冗余分片：
//
//   0     1     0x84
//   1     1     标志位，同视频包
//   2     4     帧序号
//   6     1     第几块。一帧的包不超过 128 个时只有一块；更多时均分成几块，各算各的冗余
//   7     1     这一块里的第几个冗余分片
//   8     2     参考距离，同视频包
//   10    4     这一帧的总字节数
//   14    2     发送序号
//
// 一块里有 k 个数据包、m 个冗余包，丢了其中任意不超过 m 个都能算回来（Reed-Solomon，net/fec.h）。
// 冗余包在这一帧的数据包都发完之后发。冗余包自己不重传。
//
// 一帧里除了最后一个包，其余包的负载都是满的（kMaxVideoPayload），所以包的序号直接决定
// 它在帧里的偏移，乱序到达也能直接放到位。
//
// 参考距离：每一帧只依赖一帧（编码器是这么配的，encoder.h）。平时是 1（依赖上一帧）；
// 接收端丢了帧之后，发送端可以发一个距离大于 1 的帧，越过丢掉的那几帧去参考一张接收端有的旧帧
// （参考帧失效），不用发关键帧。接收端看这个数就知道一帧解不解得了：它依赖的那一帧交付过就行。
//
// 传输层已启用基于 QUIC + SPAKE2 导出密钥的双向 AES-256-GCM 认证加密与滑动窗口防重放。
// 丢了包先看冗余包够不够算回来，不够再靠重传（nack）补；都补不回来这一帧就没了，
// 依赖它的帧也解不了，要让发送端发一帧"解得了的"（参考帧失效，够不着时才是关键帧）。
//
// 视频帧的内容 = 24 字节的帧信息（VideoFrameMeta）+ 码流。帧信息和码流一起分包，
// 所以分包 / 重组这一层不用知道它的存在。
//
// 另外两种与媒体面绑定的小包（同样经 AEAD 认证加密，仅在 QUIC 认证后的活跃会话上收发）：
//   - client_report：控制端 -> 被控端，每 100 ms 一个。用于媒体保活、对时、报丢包率、丢了帧时求救。
//   - host_report：被控端收到 client_report 后立刻回一个，带上自己的时钟，控制端据此算往返时间和时钟差。
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <vector>

namespace pf::net {

// 一个 UDP 数据报最多这么大。1200 是 QUIC 要求路径至少能过的大小，也低于 IPv6 的最小 MTU（1280）
// 减去 IP 和 UDP 头，公网上基本不会被分片。
constexpr size_t kMaxDatagram = 1200;
// 外层 AEAD 封装开销：1 字节首标记（0xA0）+ 8 字节 packet_number + 16 字节 AES-256-GCM Tag（与 media_crypto.h 一致）。
constexpr size_t kAeadOverhead = 25;
constexpr size_t kVideoHeaderSize = 16;
constexpr size_t kMaxVideoPayload = kMaxDatagram - kAeadOverhead - kVideoHeaderSize;
// 超过这个大小的帧一律当成坏包。1080p 的关键帧在 100 KB 上下。
constexpr size_t kMaxFrameBytes = 16u << 20;

enum class PacketType : uint8_t {
    video = 0,
    client_report = 1,
    host_report = 2,
    nack = 3,
    video_fec = 4,
    input = 5,
    input_ack = 6,
    audio = 7,
};

// 两端的协议版本对不上就不通。包格式有不兼容的改动时加一。
// 3：视频包头里的"包总数"换成了参考距离；client_report 多了"最新的好帧"。
constexpr uint16_t kProtocolVersion = 3;

// 看首字节判断是不是媒体包、是哪一类。不是媒体包（比如是 QUIC）返回 false。
bool classify(const uint8_t *data, size_t size, PacketType &type);

// 一帧要切成几个包。
size_t video_packet_count(size_t frame_size);

// 下面三个函数里的 ref_distance：这一帧依赖它前面第几帧，0 表示关键帧（见文件头的说明）。

// 只生成一帧里的第 packet_index 个数据报（重传用）。out 至少 kVideoHeaderSize + kMaxVideoPayload 字节。
// 返回数据报的长度；帧大小不合法或者包序号越界返回 0。
size_t build_video_packet(uint32_t frame_index, uint16_t ref_distance, const uint8_t *data, size_t size,
                          size_t packet_index, uint8_t *out);

// 把一帧切成若干个数据报，按顺序逐个交给 send。data 指向的内存只在回调期间有效。
// 帧是空的或者超过 kMaxFrameBytes 时什么也不发，返回 false。
// send 拿到的缓冲区可以改（发送端要往里填发送序号）。
using PacketSink = std::function<void(uint8_t *, size_t)>;
bool packetize_video(uint32_t frame_index, uint16_t ref_distance, const uint8_t *data, size_t size,
                     const PacketSink &send);

// 给一帧生成冗余包，逐个交给 send。percent：冗余包数是数据包数的百分之几（每块向上取整，至少 1 个）；
// 0 表示不要。返回生成了几个。
size_t packetize_fec(uint32_t frame_index, uint16_t ref_distance, const uint8_t *data, size_t size, uint32_t percent,
                     const PacketSink &send);

// 视频包和冗余包里的发送序号。data 至少 kVideoHeaderSize 字节。
uint16_t packet_sequence(const uint8_t *data);
void set_packet_sequence(uint8_t *data, uint16_t sequence);

// 接收端用发送序号估丢包率：每秒算一次"该来多少、实际来了多少"，报最近 5 秒里最高的那一次
// （涨得快、降得慢：冗余加晚了要丢帧，多加几秒只是多花点带宽）。重复的包会让它偏低。
class LossMeter {
public:
    void add(uint16_t sequence, int64_t now_us);
    uint32_t permille() const; // 千分之几

private:
    static constexpr size_t kHistory = 5;
    bool started_ = false;
    int64_t highest_ = 0; // 见过的最大序号（展开回绕之后的）
    uint64_t received_ = 0;
    int64_t window_start_us_ = 0;
    int64_t window_first_ = 0;
    uint64_t window_received_ = 0;
    uint32_t history_[kHistory] = {};
    size_t next_ = 0;
};

// 每一帧码流前面的帧信息。时间都是被控端的时钟（微秒）。
//
//   偏移  长度  含义
//   0     1     codec（pf_codec 的值）
//   1     1     参考帧窗口：编码器会回头参考最近多少帧，解码端要同时留得住这么多帧。1 = 只参考上一帧。
//   2     1     标志。bit 0：控制端带着"最新的好帧"求救时，编码器发得出恢复帧（见 client_report）；
//               没有这一位时求救只换得来关键帧。bit 1：这一帧是硬件 YUV 4:4:4 码流（0 为 4:2:0）。其余位保留，填 0。
//   3     1     保留，填 0
//   4     8     编码器吐出码流的时刻
//   12    4     桌面合成 -> 采集到，微秒
//   16    4     采集到 -> 颜色转换提交完，微秒
//   20    4     颜色转换提交完 -> 编码完，微秒
struct VideoFrameMeta {
    uint8_t codec = 0;
    uint8_t reference_window = 1;
    bool recovery = false;   // 编码器发得出恢复帧
    bool chroma_444 = false; // 硬件 YUV 4:4:4 码流
    int64_t encoded_us = 0;
    uint32_t present_to_captured_us = 0;
    uint32_t captured_to_converted_us = 0;
    uint32_t converted_to_encoded_us = 0;
};
constexpr size_t kVideoFrameMetaSize = 24;
void write_frame_meta(const VideoFrameMeta &meta, uint8_t *out); // out 至少 kVideoFrameMetaSize 字节
bool read_frame_meta(const uint8_t *data, size_t size, VideoFrameMeta &meta);

//   偏移  长度  含义
//   0     1     0x81
//   1     1     保留，填 0
//   2     2     协议版本
//   4     4     控制端每次启动随机挑的编号（非 0）。被控端靠它认出"换了一个控制端"。
//   8     4     求救的次数。控制端手里的画面接不下去了（丢了帧、解码出错……）就加一；
//               被控端看到它变大，就发一帧控制端解得了的。
//   12    8     控制端发这个包的时刻（控制端的时钟）
//   20    2     控制端量到的丢包率，千分之几。被控端据此决定加多少冗余包。
//   22    1     标志位：
//               bit0：下面的"最新的好帧"有效
//               bit1：尾部附带 12 字节 ABR 遥测扩展（总长 40 字节）
//               bit2：当前处于 4 字节 UDP 中继路径
//               bit3：接收端已关闭视频分包 NACK 重传（纯 FEC + RFI 恢复）
//   23    1     保留，填 0
//   24    4     最新的好帧：控制端交给解码器的最后一帧的帧序号。有它，被控端可以发一个只依赖
//               它（或者更早的帧）的普通帧来救场（参考帧失效）；没有（bit0 为 0）就只能发关键帧。
//               只在求救次数加一的那一刻更新，之后原样重复，直到下一次求救。
//   --- 以下 12 字节仅在 bit1=1 时存在（M5 ABR 遥测，向后兼容 28 字节旧包）---
//   28    4     standing_queue_us：帧首包单向排队延迟增量（微秒）
//   32    4     rx_rate_kbps：控制端最近实收视频+FEC 速率（kbps）
//   36    4     max_link_kbps：中继服务端或链路通告的带宽上限（kbps，0 表示无硬上限）
//
// 前 24 字节的布局各个版本都一样，所以别的版本发来的也读得出版本号（好回一句"版本对不上"）。
struct ClientReport {
    uint16_t version = kProtocolVersion;
    uint32_t client_id = 0;
    uint32_t refresh_request = 0;
    bool have_last_good = false;
    uint32_t last_good = 0;
    int64_t client_time_us = 0;
    uint16_t loss_permille = 0;
    // M5 扩展遥测（has_abr_telemetry == false 时保持原有 28 字节布局完全不变）。
    bool has_abr_telemetry = false;
    bool relay_active = false;
    bool nack_disabled = false;
    uint32_t standing_queue_us = 0;
    uint32_t rx_rate_kbps = 0;
    uint32_t max_link_kbps = 0;
};
constexpr size_t kClientReportSize = 28;
constexpr size_t kClientReportExtSize = 40;
void write_client_report(const ClientReport &report, uint8_t *out);
// 写基础 28 字节或带 ABR 遥测的 40 字节（out 至少 kClientReportExtSize 字节），返回实际写入字节数。
size_t write_client_report_ext(const ClientReport &report, uint8_t *out);
// 版本不是 kProtocolVersion 的也返回 true（只填得出版本号之前就有的字段），调用方自己看 version。
bool parse_client_report(const uint8_t *data, size_t size, ClientReport &report);

//   偏移  长度  含义
//   0     1     0x82
//   1     1     保留，填 0
//   2     2     协议版本
//   4     4     原样带回 client_report 里的编号
//   8     8     原样带回 client_report 里的时刻
//   16    8     被控端收到那个 client_report 的时刻（被控端的时钟）
//   24    4     视频流的编号。被控端每接受一次控制端（包括被控端自己重启之后）就换一个；
//               控制端看到它变了，就知道帧序号重新开始了、之前拼到一半的东西都作废。
struct HostReport {
    uint16_t version = kProtocolVersion;
    uint32_t client_id = 0;
    int64_t client_time_us = 0;
    int64_t host_time_us = 0;
    uint32_t stream_id = 0;
};
constexpr size_t kHostReportSize = 28;
void write_host_report(const HostReport &report, uint8_t *out);
bool parse_host_report(const uint8_t *data, size_t size, HostReport &report);

//   偏移  长度  含义
//   0     1     0x83
//   1     1     保留，填 0
//   2     2     后面列了几个包序号。0 表示整帧都要（这一帧一个包都没收到，不知道它有几个包）。
//   4     4     控制端的编号，同 client_report
//   8     4     帧序号
//   12    2*n   没收到的包在帧里的序号
//
// nack：控制端 -> 被控端，"这一帧的这几个包我没收到，再发一遍"。被控端留着最近发过的帧，
// 还留着就重发，不在了就不理（控制端等不到会求救，见 client_report）。
struct Nack {
    uint32_t client_id = 0;
    uint32_t frame_index = 0;
    std::vector<uint16_t> packets;
};
constexpr size_t kNackHeaderSize = 12;
constexpr size_t kMaxNackPackets = 256;
constexpr size_t kMaxNackSize = kNackHeaderSize + kMaxNackPackets * 2;
// "整帧都要"的 nack，被控端只对不超过这么多个包的小帧照办：大帧一个包都没到的可能性很小，而重发它很贵
// （那种情况控制端该求救，换一个恢复帧回来）。控制端也用它来估计一个包都没到的那一帧催不催得回来。
constexpr size_t kMaxWholeFrameResend = 8;
size_t write_nack(const Nack &nack, uint8_t *out); // out 至少 kMaxNackSize 字节；返回写了多少。多于 256 个的截掉。
bool parse_nack(const uint8_t *data, size_t size, Nack &nack);

struct AssembledFrame {
    uint32_t index = 0;
    bool keyframe = false;
    uint16_t ref_distance = 0;  // 它依赖前面第几帧；关键帧是 0
    int64_t first_packet_rx_us = 0; // 该帧第一个到达的数据包时间（接收端单调时钟，供 ABR 测单向排队延迟）
    std::vector<uint8_t> data;  // 帧信息 + 码流，和发送端交给 packetize_video 的一样
};

// 把收到的视频包拼回帧，只交付解得了的帧，并说出哪些包该让发送端重发、什么时候该向发送端求救。
//
// 一帧解得了 = 它是关键帧，或者它依赖的那一帧（帧序号 − 参考距离）交付过。
//
// 交付规则：
//   - 解得了的帧一到齐就交付，不等它前面还没到齐的帧：发送端既然越过了那些帧去参考更早的帧，
//     就不会再有帧依赖它们。被越过去的帧算丢了。
//   - 到齐了、但它依赖的帧还没到齐：最多等 max_wait（等那一帧的重传）。等不到就放弃前面的帧，
//     依赖它们的帧也跟着解不了。
//   - 确定解不了的帧（它依赖的帧已经没有了）不拼、不催，轮到它时直接算丢。
//   - 比已交付的帧更早的包（迟到、重复）直接忽略。
//
// 丢了帧、还没等来一帧解得了的，needs_refresh() 为 true：调用方应该向发送端求救。带上 last_good()，
// 发送端就能发一个依赖它（或更早的帧）的普通帧；没有 last_good 时只能要关键帧。
//
// max_wait 为 0（默认）就是"不等"：一帧到齐时，更早的没到齐的帧都算丢了。
//
// 时间都由调用方给（微秒，单调递增），这里不碰时钟。
class FrameAssembler {
public:
    void set_max_wait_us(int64_t max_wait_us) { max_wait_us_ = max_wait_us; }

    // 喂一个收到的数据报（视频包或冗余包）。
    void add(const uint8_t *data, size_t size, int64_t now_us);

    // 取下一帧可以解的画面。有就返回 true 并填 out；要一直调到返回 false 为止。
    // 没有新包到时也要隔一阵调一次：等待超时是在这里判断的。
    bool poll(int64_t now_us, AssembledFrame &out);

    // 不等重传时的简便用法：add + poll。
    bool push(const uint8_t *data, size_t size, AssembledFrame &out)
    {
        add(data, size, 0);
        return poll(0, out);
    }

    // 该催哪些包。每个要催的帧调一次 sink(帧序号, 没到的包序号)；包序号为空表示整帧一个包都没到。
    //   grace_us     发现缺包之后先等这么久再催：乱序的包稍等一下自己就到了。
    //   interval_us  同一帧催过之后隔多久再催。
    // 同一帧最多催 4 次。
    using NackSink = std::function<void(uint32_t frame_index, const std::vector<uint16_t> &packets)>;
    void collect_nacks(int64_t now_us, int64_t grace_us, int64_t interval_us, const NackSink &sink);

    // 手里有没有拼到一半、或者在等前面的帧的东西。有的话调用方要勤快点来 poll / collect_nacks。
    bool waiting() const;

    // 画面接不下去了：还没交付过任何一帧（或者调过 require_keyframe），或者丢了帧之后还没等来一帧解得了的。
    bool needs_refresh() const { return !have_delivered_ || lost_since_delivery_; }

    // 最新的一帧好画面：最后交付的那一帧。还没有（下一帧只能是关键帧）时返回 false。
    bool last_good(uint32_t &index) const
    {
        index = last_delivered_;
        return have_delivered_;
    }

    // 解码器那边出了事（解码出错、积压的帧被扔掉了……）：之前交付的帧不能再当参考，接下来只收关键帧。
    void require_keyframe()
    {
        have_delivered_ = false;
        delivered_mask_ = 0;
    }

    // 有没有多半补不回来的帧。调用方可以不等它彻底超时就先求救，两头一起等：
    //   - 催过重传、过了 patience_us 还没补齐的帧（到了一部分的，或者一个包都没到、看样子是小帧的）；
    //   - 一个包都没到、看样子是大帧、已经催过的帧。这种不看 patience_us，催的同时就算：大帧整个没了
    //     多半是一阵突发丢包，发送端也不肯整帧重发大帧（kMaxWholeFrameResend），等下去是白等。
    // 一个包都没到的帧有多大这边不知道，拿它前后最近的、见过的帧来猜：都是小帧，它多半也是。猜错了也不要紧：
    // 当成大帧，白求救一次（多一个恢复帧）；当成小帧，晚 patience_us 求救。
    bool retransmission_overdue(int64_t now_us, int64_t patience_us) const;

    // 手里有没有一帧"救场的"还没到齐：关键帧，或者越过了几帧、而它依赖的那一帧交付过的恢复帧。
    // 它一到齐画面就接上了。这时缺的只是它的几个包，催重传就能补上，调用方用不着再求救一次。
    bool rescue_pending() const;

    uint64_t frames_delivered() const { return frames_delivered_; }
    // 没到齐就被放弃的、被后面的帧越过去的、因为缺参考帧解不了的。
    uint64_t frames_lost() const { return frames_lost_; }
    uint64_t packets_invalid() const { return packets_invalid_; } // 格式不对的包
    uint64_t nacks_sent() const { return nacks_sent_; }
    uint64_t packets_recovered() const { return packets_recovered_; } // 靠冗余包算回来的数据包

    // 上次调用以来，"看着像丢了、还没催就自己到了"的包里，最晚的那个晚了多久（从发现缺它算起）。
    // 没有这样的包时是 0。调用方用它调 grace_us：网络乱序得厉害时多等一会儿，免得白催。
    int64_t take_reorder_us()
    {
        const int64_t value = reorder_us_;
        reorder_us_ = 0;
        return value;
    }

    // 同时拼着 / 等着的帧最多这么多。60 fps 下等 250 ms 是 15 帧。
    static constexpr size_t kMaxPending = 16;

private:
    struct Parity {
        uint8_t block = 0;
        uint8_t index = 0;
        std::vector<uint8_t> data;
    };
    struct Pending {
        bool used = false;
        bool known = false; // 收到过它的包（知道它有多大、依赖谁）。false = 只是从帧序号的空缺推断出它存在
        bool complete = false;
        bool hopeless = false; // 确定解不了：它依赖的帧没有了。数据已经扔掉，后面再来的包也不要
        uint32_t index = 0;
        bool keyframe = false;
        uint16_t distance = 0; // 参考距离
        uint16_t count = 0;
        uint32_t size = 0;
        uint16_t received = 0;
        uint16_t highest = 0; // 收到过的最大包序号
        std::vector<uint8_t> data;
        std::vector<bool> have;
        std::vector<Parity> parity; // 收到的冗余分片
        int64_t first_packet_us = 0;
        int64_t last_packet_us = 0;
        int64_t settled_us = 0;  // 到齐的时刻，或者被判定解不了的时刻（哪个先到算哪个）
        int64_t evidence_us = 0; // 第一次发现它缺包的时刻；0 = 还没发现
        int64_t first_nack_us = 0;
        int64_t last_nack_us = 0;
        uint8_t nacks = 0;
    };

    static void start(Pending &slot, uint32_t index, uint16_t distance, uint16_t count, uint32_t size);
    void release_slot(Pending &slot);
    Pending *find_or_start(uint32_t index, uint16_t distance, uint16_t count, uint32_t size);
    size_t sorted(Pending **out);
    bool delivered(uint32_t index) const;
    bool probably_small(uint32_t index) const;
    bool horizon(uint32_t &index) const;
    void update_hopeless(Pending *const *order, size_t count, int64_t now_us);
    void drop_older_than(uint32_t index);
    void try_recover(Pending &slot, size_t block, int64_t now_us);

    Pending pending_[kMaxPending];
    int64_t max_wait_us_ = 0;
    bool started_ = false;
    uint32_t next_index_ = 0; // 下一个该交付的帧序号：它之前的帧要么交付了，要么不要了

    // 交付过的帧（上一个关键帧以来的），解码器拿它们当参考。bit i = 帧 last_delivered_ − i 交付过。
    bool have_delivered_ = false;
    uint32_t last_delivered_ = 0;
    uint16_t last_delivered_count_ = 0; // 最后交付的那一帧有几个包
    uint64_t delivered_mask_ = 0;
    bool lost_since_delivery_ = false; // 上一次交付之后又丢了帧

    uint64_t frames_delivered_ = 0;
    uint64_t frames_lost_ = 0;
    uint64_t packets_invalid_ = 0;
    uint64_t nacks_sent_ = 0;
    uint64_t packets_recovered_ = 0;
    int64_t reorder_us_ = 0;
};

} // namespace pf::net
