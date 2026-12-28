#include "media_packet.h"

#include "fec.h"

#include <algorithm>
#include <cstring>

namespace pf::net {

namespace {

constexpr uint8_t kMediaMarker = 0x80;
constexpr uint8_t kMediaMarkerMask = 0xc0;
constexpr uint8_t kFlagKeyframe = 0x01;
// 同一帧最多催几次。再多就不催了，等不到的话由"最多等多久"来收场。
constexpr uint8_t kMaxNacksPerFrame = 4;

void put_u16(uint8_t *p, uint16_t v)
{
    p[0] = static_cast<uint8_t>(v >> 8);
    p[1] = static_cast<uint8_t>(v);
}

void put_u32(uint8_t *p, uint32_t v)
{
    p[0] = static_cast<uint8_t>(v >> 24);
    p[1] = static_cast<uint8_t>(v >> 16);
    p[2] = static_cast<uint8_t>(v >> 8);
    p[3] = static_cast<uint8_t>(v);
}

uint16_t get_u16(const uint8_t *p)
{
    return static_cast<uint16_t>((p[0] << 8) | p[1]);
}

uint32_t get_u32(const uint8_t *p)
{
    return (static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16)
        | (static_cast<uint32_t>(p[2]) << 8) | static_cast<uint32_t>(p[3]);
}

void put_u64(uint8_t *p, uint64_t v)
{
    put_u32(p, static_cast<uint32_t>(v >> 32));
    put_u32(p + 4, static_cast<uint32_t>(v));
}

uint64_t get_u64(const uint8_t *p)
{
    return (static_cast<uint64_t>(get_u32(p)) << 32) | get_u32(p + 4);
}

// 帧序号会回绕，比较先后要看差值的符号。
int32_t index_diff(uint32_t a, uint32_t b)
{
    return static_cast<int32_t>(a - b);
}

} // namespace

bool classify(const uint8_t *data, size_t size, PacketType &type)
{
    if (size == 0 || (data[0] & kMediaMarkerMask) != kMediaMarker) {
        return false;
    }
    const uint8_t raw = data[0] & static_cast<uint8_t>(~kMediaMarkerMask);
    if (raw > static_cast<uint8_t>(PacketType::audio)) {
        return false;
    }
    type = static_cast<PacketType>(raw);
    return true;
}

size_t video_packet_count(size_t frame_size)
{
    return (frame_size + kMaxVideoPayload - 1) / kMaxVideoPayload;
}

size_t build_video_packet(uint32_t frame_index, uint16_t ref_distance, const uint8_t *data, size_t size,
                          size_t packet_index, uint8_t *out)
{
    if (size == 0 || size > kMaxFrameBytes) {
        return 0;
    }
    const size_t count = video_packet_count(size);
    if (packet_index >= count) {
        return 0;
    }
    const size_t offset = packet_index * kMaxVideoPayload;
    const size_t length = std::min(kMaxVideoPayload, size - offset);
    out[0] = kMediaMarker | static_cast<uint8_t>(PacketType::video);
    out[1] = ref_distance == 0 ? kFlagKeyframe : 0;
    put_u32(out + 2, frame_index);
    put_u16(out + 6, static_cast<uint16_t>(packet_index));
    put_u16(out + 8, ref_distance);
    put_u32(out + 10, static_cast<uint32_t>(size));
    put_u16(out + 14, 0);
    std::memcpy(out + kVideoHeaderSize, data + offset, length);
    return kVideoHeaderSize + length;
}

namespace {

// 一帧的包怎么分块算冗余：不超过 kFecMaxBlockData 个就一块，更多就均分。
struct FecBlock {
    size_t first = 0;  // 这一块的第一个数据包
    size_t count = 0;  // 这一块有几个数据包
    size_t length = 0; // 冗余分片的长度
};

size_t fec_block_count(size_t packets)
{
    return (packets + kFecMaxBlockData - 1) / kFecMaxBlockData;
}

size_t fec_packets_per_block(size_t packets)
{
    const size_t blocks = fec_block_count(packets);
    return (packets + blocks - 1) / blocks;
}

FecBlock fec_block(size_t packets, size_t frame_size, size_t block)
{
    const size_t per = fec_packets_per_block(packets);
    FecBlock out;
    out.first = block * per;
    out.count = std::min(per, packets - out.first);
    // 除了一帧的最后一个包，数据包都是满的。只有"这一块就是最后那一个包"时冗余才用得着短一点。
    out.length = out.count == 1 && out.first == packets - 1 ? frame_size - out.first * kMaxVideoPayload
                                                             : kMaxVideoPayload;
    return out;
}

FecShard data_shard(const uint8_t *frame, size_t frame_size, size_t packet)
{
    const size_t offset = packet * kMaxVideoPayload;
    return {frame + offset, std::min(kMaxVideoPayload, frame_size - offset)};
}

} // namespace

size_t packetize_fec(uint32_t frame_index, uint16_t ref_distance, const uint8_t *data, size_t size, uint32_t percent,
                     const PacketSink &send)
{
    if (percent == 0 || size == 0 || size > kMaxFrameBytes) {
        return 0;
    }
    const size_t packets = video_packet_count(size);
    const size_t blocks = fec_block_count(packets);
    FecShard shards[kFecMaxBlockData];
    uint8_t datagram[kVideoHeaderSize + kMaxVideoPayload];
    size_t sent = 0;
    for (size_t b = 0; b < blocks; ++b) {
        const FecBlock block = fec_block(packets, size, b);
        for (size_t i = 0; i < block.count; ++i) {
            shards[i] = data_shard(data, size, block.first + i);
        }
        const size_t parity = std::clamp<size_t>((block.count * percent + 99) / 100, 1, kFecMaxBlockParity);
        for (size_t j = 0; j < parity; ++j) {
            datagram[0] = kMediaMarker | static_cast<uint8_t>(PacketType::video_fec);
            datagram[1] = ref_distance == 0 ? kFlagKeyframe : 0;
            put_u32(datagram + 2, frame_index);
            datagram[6] = static_cast<uint8_t>(b);
            datagram[7] = static_cast<uint8_t>(j);
            put_u16(datagram + 8, ref_distance);
            put_u32(datagram + 10, static_cast<uint32_t>(size));
            put_u16(datagram + 14, 0);
            fec_encode(shards, block.count, j, datagram + kVideoHeaderSize, block.length);
            send(datagram, kVideoHeaderSize + block.length);
            ++sent;
        }
    }
    return sent;
}

uint16_t packet_sequence(const uint8_t *data)
{
    return get_u16(data + 14);
}

void set_packet_sequence(uint8_t *data, uint16_t sequence)
{
    put_u16(data + 14, sequence);
}

void LossMeter::add(uint16_t sequence, int64_t now_us)
{
    if (!started_) {
        // 第一个包只用来定起点。
        started_ = true;
        highest_ = sequence;
        window_start_us_ = now_us;
        window_first_ = highest_;
        return;
    }
    const int16_t delta = static_cast<int16_t>(static_cast<uint16_t>(sequence - static_cast<uint16_t>(highest_)));
    if (delta > 0) {
        highest_ += delta;
    }
    ++received_;
    if (now_us - window_start_us_ < 1000000) {
        return;
    }
    const uint64_t expected = static_cast<uint64_t>(highest_ - window_first_);
    const uint64_t got = received_ - window_received_;
    if (expected < 50) {
        return; // 包太少，算出来的比例没有意义；接着攒
    }
    history_[next_++ % kHistory] = static_cast<uint32_t>((expected > got ? expected - got : 0) * 1000 / expected);
    window_start_us_ = now_us;
    window_first_ = highest_;
    window_received_ = received_;
}

uint32_t LossMeter::permille() const
{
    return *std::max_element(history_, history_ + kHistory);
}

bool packetize_video(uint32_t frame_index, uint16_t ref_distance, const uint8_t *data, size_t size,
                     const PacketSink &send)
{
    if (size == 0 || size > kMaxFrameBytes) {
        return false;
    }
    const size_t count = video_packet_count(size);
    uint8_t datagram[kVideoHeaderSize + kMaxVideoPayload];
    for (size_t i = 0; i < count; ++i) {
        send(datagram, build_video_packet(frame_index, ref_distance, data, size, i, datagram));
    }
    return true;
}

constexpr uint8_t kMetaFlagRecovery = 0x01;
constexpr uint8_t kMetaFlagChroma444 = 0x02;

void write_frame_meta(const VideoFrameMeta &meta, uint8_t *out)
{
    std::memset(out, 0, kVideoFrameMetaSize);
    out[0] = meta.codec;
    out[1] = meta.reference_window;
    uint8_t flags = 0;
    if (meta.recovery) {
        flags |= kMetaFlagRecovery;
    }
    if (meta.chroma_444) {
        flags |= kMetaFlagChroma444;
    }
    out[2] = flags;
    put_u64(out + 4, static_cast<uint64_t>(meta.encoded_us));
    put_u32(out + 12, meta.present_to_captured_us);
    put_u32(out + 16, meta.captured_to_converted_us);
    put_u32(out + 20, meta.converted_to_encoded_us);
}

bool read_frame_meta(const uint8_t *data, size_t size, VideoFrameMeta &meta)
{
    if (size < kVideoFrameMetaSize) {
        return false;
    }
    meta.codec = data[0];
    meta.reference_window = std::max<uint8_t>(data[1], 1);
    meta.recovery = (data[2] & kMetaFlagRecovery) != 0;
    meta.chroma_444 = (data[2] & kMetaFlagChroma444) != 0;
    meta.encoded_us = static_cast<int64_t>(get_u64(data + 4));
    meta.present_to_captured_us = get_u32(data + 12);
    meta.captured_to_converted_us = get_u32(data + 16);
    meta.converted_to_encoded_us = get_u32(data + 20);
    return true;
}

namespace {

constexpr uint8_t kReportFlagLastGood = 0x01;
constexpr uint8_t kReportFlagAbrTelemetry = 0x02;
constexpr uint8_t kReportFlagRelayActive = 0x04;
constexpr uint8_t kReportFlagNackDisabled = 0x08;
// client_report 里各个版本都有的那一段（见头文件里的说明）。
constexpr size_t kClientReportCommonSize = 24;

} // namespace

void write_client_report(const ClientReport &report, uint8_t *out)
{
    std::memset(out, 0, kClientReportSize);
    out[0] = kMediaMarker | static_cast<uint8_t>(PacketType::client_report);
    put_u16(out + 2, report.version);
    put_u32(out + 4, report.client_id);
    put_u32(out + 8, report.refresh_request);
    put_u64(out + 12, static_cast<uint64_t>(report.client_time_us));
    put_u16(out + 20, report.loss_permille);
    uint8_t flags = report.have_last_good ? kReportFlagLastGood : 0;
    if (report.relay_active) {
        flags |= kReportFlagRelayActive;
    }
    if (report.nack_disabled) {
        flags |= kReportFlagNackDisabled;
    }
    out[22] = flags;
    put_u32(out + 24, report.have_last_good ? report.last_good : 0);
}

size_t write_client_report_ext(const ClientReport &report, uint8_t *out)
{
    write_client_report(report, out);
    if (!report.has_abr_telemetry) {
        return kClientReportSize;
    }
    out[22] |= kReportFlagAbrTelemetry;
    put_u32(out + 28, report.standing_queue_us);
    put_u32(out + 32, report.rx_rate_kbps);
    put_u32(out + 36, report.max_link_kbps);
    return kClientReportExtSize;
}

// 两种 report 都只要求"至少这么长"：以后在尾部加字段，旧版本照样能读前面的部分。
bool parse_client_report(const uint8_t *data, size_t size, ClientReport &report)
{
    if (size < kClientReportCommonSize
        || data[0] != (kMediaMarker | static_cast<uint8_t>(PacketType::client_report))) {
        return false;
    }
    report.version = get_u16(data + 2);
    report.client_id = get_u32(data + 4);
    report.refresh_request = get_u32(data + 8);
    report.client_time_us = static_cast<int64_t>(get_u64(data + 12));
    report.loss_permille = get_u16(data + 20);
    report.have_last_good = false;
    report.last_good = 0;
    report.has_abr_telemetry = false;
    report.relay_active = false;
    report.nack_disabled = false;
    report.standing_queue_us = 0;
    report.rx_rate_kbps = 0;
    report.max_link_kbps = 0;
    if (report.version == kProtocolVersion) {
        if (size < kClientReportSize) {
            return false;
        }
        const uint8_t flags = data[22];
        report.have_last_good = (flags & kReportFlagLastGood) != 0;
        report.last_good = report.have_last_good ? get_u32(data + 24) : 0;
        report.relay_active = (flags & kReportFlagRelayActive) != 0;
        report.nack_disabled = (flags & kReportFlagNackDisabled) != 0;
        if ((flags & kReportFlagAbrTelemetry) != 0) {
            if (size < kClientReportExtSize) {
                return false;
            }
            report.has_abr_telemetry = true;
            report.standing_queue_us = get_u32(data + 28);
            report.rx_rate_kbps = get_u32(data + 32);
            report.max_link_kbps = get_u32(data + 36);
        }
    }
    return report.client_id != 0;
}

void write_host_report(const HostReport &report, uint8_t *out)
{
    std::memset(out, 0, kHostReportSize);
    out[0] = kMediaMarker | static_cast<uint8_t>(PacketType::host_report);
    put_u16(out + 2, report.version);
    put_u32(out + 4, report.client_id);
    put_u64(out + 8, static_cast<uint64_t>(report.client_time_us));
    put_u64(out + 16, static_cast<uint64_t>(report.host_time_us));
    put_u32(out + 24, report.stream_id);
}

bool parse_host_report(const uint8_t *data, size_t size, HostReport &report)
{
    if (size < kHostReportSize || data[0] != (kMediaMarker | static_cast<uint8_t>(PacketType::host_report))) {
        return false;
    }
    report.version = get_u16(data + 2);
    report.client_id = get_u32(data + 4);
    report.client_time_us = static_cast<int64_t>(get_u64(data + 8));
    report.host_time_us = static_cast<int64_t>(get_u64(data + 16));
    report.stream_id = get_u32(data + 24);
    return true;
}

size_t write_nack(const Nack &nack, uint8_t *out)
{
    const size_t count = std::min(nack.packets.size(), kMaxNackPackets);
    out[0] = kMediaMarker | static_cast<uint8_t>(PacketType::nack);
    out[1] = 0;
    put_u16(out + 2, static_cast<uint16_t>(count));
    put_u32(out + 4, nack.client_id);
    put_u32(out + 8, nack.frame_index);
    for (size_t i = 0; i < count; ++i) {
        put_u16(out + kNackHeaderSize + i * 2, nack.packets[i]);
    }
    return kNackHeaderSize + count * 2;
}

bool parse_nack(const uint8_t *data, size_t size, Nack &nack)
{
    if (size < kNackHeaderSize || data[0] != (kMediaMarker | static_cast<uint8_t>(PacketType::nack))) {
        return false;
    }
    const size_t count = get_u16(data + 2);
    if (count > kMaxNackPackets || size < kNackHeaderSize + count * 2) {
        return false;
    }
    nack.client_id = get_u32(data + 4);
    nack.frame_index = get_u32(data + 8);
    nack.packets.resize(count);
    for (size_t i = 0; i < count; ++i) {
        nack.packets[i] = get_u16(data + kNackHeaderSize + i * 2);
    }
    return nack.client_id != 0;
}

// ---- FrameAssembler ----

void FrameAssembler::start(Pending &slot, uint32_t index, uint16_t distance, uint16_t count, uint32_t size)
{
    slot.known = true;
    slot.index = index;
    slot.keyframe = distance == 0;
    slot.distance = distance;
    slot.count = count;
    slot.size = size;
    slot.received = 0;
    slot.highest = 0;
    slot.complete = false;
    slot.hopeless = false;
    slot.data.assign(size, 0);
    slot.have.assign(count, false);
    slot.parity.clear();
}

FrameAssembler::Pending *FrameAssembler::find_or_start(uint32_t index, uint16_t distance, uint16_t count,
                                                       uint32_t size)
{
    Pending *free_slot = nullptr;
    Pending *oldest = nullptr;
    for (Pending &slot : pending_) {
        if (!slot.used) {
            if (free_slot == nullptr) {
                free_slot = &slot;
            }
            continue;
        }
        if (slot.index == index) {
            if (!slot.known) {
                // 之前只知道"这一帧存在、但一个包都没到"，现在第一个包来了。催过几次的记录留着。
                start(slot, index, distance, count, size);
                return &slot;
            }
            // 同一帧的包，包头里的帧信息必须一致。
            return slot.count == count && slot.size == size && slot.distance == distance ? &slot : nullptr;
        }
        if (oldest == nullptr || index_diff(slot.index, oldest->index) < 0) {
            oldest = &slot;
        }
    }

    Pending *slot = free_slot;
    if (slot == nullptr) {
        // 满了：放弃最早的那一帧，除非新来的比它还早。
        if (index_diff(index, oldest->index) < 0) {
            return nullptr;
        }
        slot = oldest;
    }
    *slot = Pending{};
    slot->used = true;
    start(*slot, index, distance, count, size);
    return slot;
}

void FrameAssembler::add(const uint8_t *data, size_t size, int64_t now_us)
{
    PacketType type{};
    if (size < kVideoHeaderSize || !classify(data, size, type)
        || (type != PacketType::video && type != PacketType::video_fec)) {
        ++packets_invalid_;
        return;
    }
    const bool fec = type == PacketType::video_fec;
    const bool keyframe = (data[1] & kFlagKeyframe) != 0;
    const uint32_t index = get_u32(data + 2);
    const uint16_t distance = get_u16(data + 8);
    const uint32_t frame_size = get_u32(data + 10);
    const size_t payload = size - kVideoHeaderSize;

    // 包头里的几个数必须互相对得上，否则当坏包扔掉。关键帧谁也不依赖，别的帧总得依赖前面的某一帧。
    if (frame_size == 0 || frame_size > kMaxFrameBytes || keyframe != (distance == 0)) {
        ++packets_invalid_;
        return;
    }
    const uint16_t count = static_cast<uint16_t>(video_packet_count(frame_size));
    uint16_t packet = 0;      // 视频包：帧里的第几个包
    size_t block = 0;         // 冗余包：第几块
    uint8_t parity_index = 0; // 冗余包：块里的第几个冗余分片
    size_t offset = 0;
    if (!fec) {
        packet = get_u16(data + 6);
        if (packet >= count) {
            ++packets_invalid_;
            return;
        }
        offset = static_cast<size_t>(packet) * kMaxVideoPayload;
        if (payload != std::min(kMaxVideoPayload, static_cast<size_t>(frame_size) - offset)) {
            ++packets_invalid_;
            return;
        }
        block = packet / fec_packets_per_block(count);
    } else {
        block = data[6];
        parity_index = data[7];
        if (block >= fec_block_count(count) || parity_index >= kFecMaxBlockParity
            || payload != fec_block(count, frame_size, block).length) {
            ++packets_invalid_;
            return;
        }
    }

    // 已经交付过、或者已经放弃的帧：迟到或重复的包。
    if (started_ && index_diff(index, next_index_) < 0) {
        return;
    }

    Pending *slot = find_or_start(index, distance, count, frame_size);
    if (slot == nullptr) {
        ++packets_invalid_;
        return;
    }
    if (slot->complete || slot->hopeless) {
        return; // 重复的、用不上了的冗余包，或者这一帧反正解不了
    }
    if (slot->first_packet_us == 0) {
        slot->first_packet_us = now_us;
    }

    if (fec) {
        for (const Parity &have : slot->parity) {
            if (have.block == block && have.index == parity_index) {
                return; // 重复
            }
        }
        Parity parity;
        parity.block = static_cast<uint8_t>(block);
        parity.index = parity_index;
        parity.data.assign(data + kVideoHeaderSize, data + size);
        slot->parity.push_back(std::move(parity));
        slot->last_packet_us = now_us;
        try_recover(*slot, block, now_us);
        return;
    }

    if (slot->have[packet]) {
        return; // 重复
    }
    if (slot->evidence_us != 0 && slot->nacks == 0 && (packet < slot->highest || !slot->parity.empty())) {
        // 被后面的包越过去、已经记成"缺"的包，没催就自己到了：只是乱序。
        reorder_us_ = std::max(reorder_us_, now_us - slot->evidence_us);
    }
    slot->have[packet] = true;
    slot->highest = std::max(slot->highest, packet);
    slot->last_packet_us = now_us;
    std::memcpy(slot->data.data() + offset, data + kVideoHeaderSize, payload);
    if (++slot->received == slot->count) {
        slot->complete = true;
        slot->settled_us = now_us;
    } else if (!slot->parity.empty()) {
        try_recover(*slot, block, now_us);
    }
}

// 这一块里缺的数据包，手里的冗余包够不够把它们算回来。够就算。
void FrameAssembler::try_recover(Pending &slot, size_t block_index, int64_t now_us)
{
    const FecBlock block = fec_block(slot.count, slot.data.size(), block_index);
    FecShard shards[kFecMaxBlockData];
    FecMissing missing[kFecMaxBlockParity];
    size_t missing_count = 0;
    for (size_t i = 0; i < block.count; ++i) {
        shards[i] = data_shard(slot.data.data(), slot.data.size(), block.first + i);
        if (slot.have[block.first + i]) {
            continue;
        }
        if (missing_count == kFecMaxBlockParity) {
            return; // 缺得比冗余的上限还多
        }
        missing[missing_count].index = i;
        missing[missing_count].out = slot.data.data() + (block.first + i) * kMaxVideoPayload;
        missing[missing_count].size = shards[i].size;
        ++missing_count;
        shards[i].data = nullptr;
    }
    if (missing_count == 0) {
        return;
    }

    FecShard parity[kFecMaxBlockParity];
    uint8_t parity_indices[kFecMaxBlockParity];
    size_t parity_count = 0;
    for (const Parity &have : slot.parity) {
        if (have.block == block_index && parity_count < kFecMaxBlockParity) {
            parity[parity_count] = {have.data.data(), have.data.size()};
            parity_indices[parity_count] = have.index;
            ++parity_count;
        }
    }
    if (parity_count < missing_count
        || !fec_recover(shards, block.count, parity, parity_indices, parity_count, block.length, missing,
                        missing_count)) {
        return;
    }

    for (size_t i = 0; i < missing_count; ++i) {
        slot.have[block.first + missing[i].index] = true;
    }
    slot.received = static_cast<uint16_t>(slot.received + missing_count);
    packets_recovered_ += missing_count;
    if (slot.received == slot.count) {
        slot.complete = true;
        slot.settled_us = now_us;
    }
}

void FrameAssembler::release_slot(Pending &slot)
{
    slot.used = false;
    // 保留 pending_[0..1] 的常规容量免去高频帧分配；高位槽（>=2）或超大关键帧退场时立刻归还堆内存。
    const size_t idx = static_cast<size_t>(&slot - pending_);
    constexpr size_t kWarmSlots = 2;
    constexpr size_t kWarmMaxBytes = 256u << 10;
    if (idx >= kWarmSlots || slot.data.capacity() > kWarmMaxBytes) {
        std::vector<uint8_t>().swap(slot.data);
        std::vector<bool>().swap(slot.have);
        std::vector<Parity>().swap(slot.parity);
    } else {
        slot.data.clear();
        slot.have.clear();
        slot.parity.clear();
    }
}

void FrameAssembler::drop_older_than(uint32_t index)
{
    for (Pending &slot : pending_) {
        if (slot.used && index_diff(slot.index, index) < 0) {
            release_slot(slot);
        }
    }
}

// 手里的帧，按帧序号从早到晚排。out 至少 kMaxPending 个位置；返回有几个。
size_t FrameAssembler::sorted(Pending **out)
{
    size_t count = 0;
    for (Pending &slot : pending_) {
        if (!slot.used) {
            continue;
        }
        // 插入排序：最多 16 个。（不用 std::sort：坏包可以塞进来序号相差极远的帧，那时"谁先谁后"不满足传递性。）
        size_t at = count++;
        while (at > 0 && index_diff(slot.index, out[at - 1]->index) < 0) {
            out[at] = out[at - 1];
            --at;
        }
        out[at] = &slot;
    }
    return count;
}

bool FrameAssembler::delivered(uint32_t index) const
{
    if (!have_delivered_) {
        return false;
    }
    const int32_t age = index_diff(last_delivered_, index);
    return age >= 0 && age < 64 && ((delivered_mask_ >> age) & 1) != 0;
}

// 从哪一帧起，手里的帧还有可能解得了：
//   - 交付过帧：从下一个该交付的帧起（再早的要么交付了，要么不要了）。
//   - 一帧都没交付过（或者解码器被重置了）：从手里最早的那个关键帧起。连关键帧都没有就返回 false。
bool FrameAssembler::horizon(uint32_t &index) const
{
    if (have_delivered_) {
        index = next_index_;
        return true;
    }
    bool found = false;
    for (const Pending &slot : pending_) {
        if (slot.used && slot.known && slot.keyframe && (!found || index_diff(slot.index, index) < 0)) {
            found = true;
            index = slot.index;
        }
    }
    return found;
}

// 找出确定解不了的帧：它依赖的那一帧没有交付过，也等不来了。order 是 sorted() 排好的。
void FrameAssembler::update_hopeless(Pending *const *order, size_t count, int64_t now_us)
{
    uint32_t first_possible = 0;
    const bool any_possible = horizon(first_possible);
    for (size_t i = 0; i < count; ++i) {
        Pending &slot = *order[i];
        if (!slot.known || slot.keyframe || slot.hopeless) {
            continue;
        }
        const uint32_t base = slot.index - slot.distance;
        if (delivered(base)) {
            continue;
        }
        bool hopeless = !any_possible || index_diff(base, first_possible) < 0;
        if (!hopeless) {
            // 它依赖的帧还在手里（或者还没露面）。那一帧解不了的话，这一帧也跟着解不了。
            for (size_t j = 0; j < i; ++j) {
                if (order[j]->index == base) {
                    hopeless = order[j]->known && order[j]->hopeless;
                    break;
                }
            }
        }
        if (!hopeless) {
            continue;
        }
        slot.hopeless = true;
        if (!slot.complete) {
            slot.settled_us = now_us;
        }
        std::vector<uint8_t>().swap(slot.data);
        slot.have.clear();
        slot.parity.clear();
    }
}

bool FrameAssembler::poll(int64_t now_us, AssembledFrame &out)
{
    for (;;) {
        Pending *order[kMaxPending];
        const size_t count = sorted(order);
        update_hopeless(order, count, now_us);

        // 从早到晚找：第一个现在就解得了的帧；在它之前，第一个"有了定论"（到齐了，或者确定解不了）的帧。
        Pending *ready = nullptr;
        Pending *settled = nullptr;
        size_t settled_at = 0;
        for (size_t i = 0; i < count && ready == nullptr; ++i) {
            Pending &slot = *order[i];
            if (slot.complete && !slot.hopeless && (slot.keyframe || delivered(slot.index - slot.distance))) {
                ready = &slot;
            } else if (settled == nullptr && (slot.complete || slot.hopeless)) {
                settled = &slot;
                settled_at = i;
            }
        }

        if (ready != nullptr) {
            // 解得了就交付，不等它前面的帧：发送端越过了它们，之后也不会有帧再依赖它们。
            if (started_) {
                frames_lost_ += static_cast<uint32_t>(index_diff(ready->index, next_index_));
            }
            started_ = true;
            next_index_ = ready->index + 1;
            drop_older_than(ready->index);

            const uint32_t step = ready->index - last_delivered_;
            if (ready->keyframe || !have_delivered_ || step >= 64) {
                delivered_mask_ = 1; // 关键帧之前的帧，解码器不会再拿来当参考
            } else {
                delivered_mask_ = (delivered_mask_ << step) | 1;
            }
            have_delivered_ = true;
            last_delivered_ = ready->index;
            last_delivered_count_ = ready->count;
            lost_since_delivery_ = false;

            out.index = ready->index;
            out.keyframe = ready->keyframe;
            out.ref_distance = ready->distance;
            out.first_packet_rx_us = ready->first_packet_us;
            out.data.swap(ready->data);
            release_slot(*ready);
            ++frames_delivered_;
            return true;
        }
        if (settled == nullptr) {
            return false; // 手里的帧都还没到齐
        }

        if (started_ && settled->index == next_index_) {
            // 轮到它了，可它解不了。
            ++frames_lost_;
            next_index_ = settled->index + 1;
            release_slot(*settled);
            lost_since_delivery_ = true;
            continue;
        }

        // 它前面还有没到齐的帧。在限定的时间里等（等重传）；等不到就放弃前面的。
        // 一帧都没交付过时，只有前面确实有一个拼到一半、解得了的帧（关键帧，或者接在它后面的帧）才值得等：
        // 不等的话，它后面先到齐的帧会把它挤掉，白白再要一次关键帧。
        bool worth_waiting = have_delivered_;
        for (size_t i = 0; i < settled_at && !worth_waiting; ++i) {
            worth_waiting = order[i]->known && !order[i]->hopeless;
        }
        if (worth_waiting && now_us - settled->settled_us < max_wait_us_) {
            return false;
        }
        if (started_) {
            frames_lost_ += static_cast<uint32_t>(index_diff(settled->index, next_index_));
        }
        started_ = true;
        next_index_ = settled->index;
        drop_older_than(settled->index);
        lost_since_delivery_ = true;
        // 再转一圈：它依赖的帧没了，会被判成解不了，然后在上面算丢。
    }
}

bool FrameAssembler::waiting() const
{
    for (const Pending &slot : pending_) {
        if (slot.used) {
            return true;
        }
    }
    return false;
}

// 一个包都没到的那一帧，看样子是不是小帧（发送端肯整帧重发的那种）：它前面、后面最近的见过的帧都是小帧。
// 前面的手里没有，就看最后交付的那一帧；哪一边没得看，就不当它是小帧。
bool FrameAssembler::probably_small(uint32_t index) const
{
    const Pending *before = nullptr;
    const Pending *after = nullptr;
    for (const Pending &slot : pending_) {
        if (!slot.used || !slot.known) {
            continue;
        }
        const int32_t offset = index_diff(slot.index, index);
        if (offset < 0 && (before == nullptr || index_diff(slot.index, before->index) > 0)) {
            before = &slot;
        } else if (offset > 0 && (after == nullptr || index_diff(slot.index, after->index) < 0)) {
            after = &slot;
        }
    }
    if (after == nullptr || after->count > kMaxWholeFrameResend) {
        return false;
    }
    if (before != nullptr) {
        return before->count <= kMaxWholeFrameResend;
    }
    return have_delivered_ && last_delivered_count_ <= kMaxWholeFrameResend;
}

bool FrameAssembler::retransmission_overdue(int64_t now_us, int64_t patience_us) const
{
    for (const Pending &slot : pending_) {
        if (!slot.used || slot.complete || slot.hopeless || slot.first_nack_us == 0) {
            continue;
        }
        // 到了一部分的帧，缺的那几个包发送端一定会重发，值得等一等；一个包都没到的小帧，它会整帧重发，一样。
        // 一个包都没到的大帧不等：它不肯整帧重发，而且大帧整个没了多半是一阵突发丢包、前后的帧一起没了。
        if ((!slot.known && !probably_small(slot.index)) || now_us - slot.first_nack_us >= patience_us) {
            return true;
        }
    }
    return false;
}

bool FrameAssembler::rescue_pending() const
{
    for (const Pending &slot : pending_) {
        if (slot.used && slot.known && !slot.complete && !slot.hopeless
            && (slot.keyframe || (slot.distance > 1 && delivered(slot.index - slot.distance)))) {
            return true;
        }
    }
    return false;
}

// 一帧的包是一口气发出来的。最新的那一帧这么久（再加上 grace）没来新包，就当剩下的丢了。
constexpr int64_t kTailQuietUs = 12000;

void FrameAssembler::collect_nacks(int64_t now_us, int64_t grace_us, int64_t interval_us, const NackSink &sink)
{
    {
        // 解不了的帧不催：先把它们认出来。
        Pending *order[kMaxPending];
        const size_t count = sorted(order);
        update_hopeless(order, count, now_us);
    }

    // 收到过包的帧里最新的那一个。比它早的帧，没到的包不会再自己来了。
    bool have_newest = false;
    uint32_t newest = 0;
    for (const Pending &slot : pending_) {
        if (slot.used && slot.known && (!have_newest || index_diff(slot.index, newest) > 0)) {
            have_newest = true;
            newest = slot.index;
        }
    }
    if (!have_newest) {
        return;
    }

    // 从这一帧起的帧才值得催；再早的补齐了也解不了。
    uint32_t first_possible = 0;
    if (!horizon(first_possible)) {
        return;
    }

    // 一个包都没到的帧（小帧只有一个包，丢了就是整帧没了）：给它占一个位置，好记着催过没有。
    if (index_diff(newest, first_possible) > 0
        && index_diff(newest, first_possible) < static_cast<int32_t>(kMaxPending)) {
        for (uint32_t index = first_possible; index != newest; ++index) {
            Pending *free_slot = nullptr;
            bool present = false;
            for (Pending &slot : pending_) {
                if (slot.used && slot.index == index) {
                    present = true;
                    break;
                }
                if (!slot.used && free_slot == nullptr) {
                    free_slot = &slot;
                }
            }
            if (!present && free_slot != nullptr) {
                *free_slot = Pending{};
                free_slot->used = true;
                free_slot->index = index;
            }
        }
    }

    std::vector<uint16_t> missing;
    for (Pending &slot : pending_) {
        if (!slot.used || slot.complete || slot.hopeless || slot.nacks >= kMaxNacksPerFrame
            || index_diff(slot.index, first_possible) < 0) {
            continue;
        }

        // 哪些包算丢了：
        //   - 后面的帧已经有包到了、这一帧的冗余包到了、或者这一帧很久没来新包了：没到的全算。
        //   - 否则只算"比已经到的最大序号小"的那些（它们被后面的包越过去了）。
        missing.clear();
        if (slot.known) {
            // 冗余包是在数据包都发完之后发的：收到过冗余包，这一帧的数据包就都该到了。
            const bool whole = index_diff(slot.index, newest) < 0 || !slot.parity.empty()
                || now_us - slot.last_packet_us >= grace_us + kTailQuietUs;
            const size_t limit = whole ? slot.count : slot.highest;
            for (size_t i = 0; i < limit && missing.size() < kMaxNackPackets; ++i) {
                if (!slot.have[i]) {
                    missing.push_back(static_cast<uint16_t>(i));
                }
            }
            if (missing.empty()) {
                continue;
            }
        }

        // 乱序到达的包稍等一下自己就来了，所以发现之后先等 grace_us 再催；催过之后隔 interval_us 再催。
        if (slot.evidence_us == 0) {
            slot.evidence_us = now_us;
        }
        if (now_us - slot.evidence_us < grace_us || (slot.nacks != 0 && now_us - slot.last_nack_us < interval_us)) {
            continue;
        }
        if (slot.nacks == 0) {
            slot.first_nack_us = now_us;
        }
        slot.last_nack_us = now_us;
        ++slot.nacks;
        ++nacks_sent_;
        sink(slot.index, missing); // missing 为空 = 整帧
    }
}

} // namespace pf::net
