// 媒体包的分包和重组（core/src/net/media_packet.h）。纯逻辑，不需要显卡和网络。

#include "bitstream_dimensions.h"
#include "net/clock_sync.h"
#include "net/fec.h"
#include "net/media_packet.h"
#include "net/net_sim.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <vector>

using namespace pf::net;

namespace {

int failures = 0;

#define CHECK(condition)                                                        \
    do {                                                                        \
        if (!(condition)) {                                                     \
            std::printf("FAILED %s:%d: %s\n", __FILE__, __LINE__, #condition); \
            ++failures;                                                         \
        }                                                                       \
    } while (0)

using Datagram = std::vector<uint8_t>;

std::vector<uint8_t> make_frame(size_t size, uint32_t seed)
{
    std::mt19937 rng(seed);
    std::vector<uint8_t> frame(size);
    for (uint8_t &byte : frame) {
        byte = static_cast<uint8_t>(rng());
    }
    return frame;
}

// distance：参考距离，这一帧依赖它前面第几帧；0 = 关键帧。
std::vector<Datagram> packetize_at(uint32_t index, uint16_t distance, const std::vector<uint8_t> &frame)
{
    std::vector<Datagram> out;
    const bool ok = packetize_video(index, distance, frame.data(), frame.size(),
                                    [&out](const uint8_t *data, size_t size) { out.emplace_back(data, data + size); });
    CHECK(ok);
    return out;
}

// 关键帧，或者依赖上一帧的普通帧。
std::vector<Datagram> packetize(uint32_t index, bool keyframe, const std::vector<uint8_t> &frame)
{
    return packetize_at(index, keyframe ? 0 : 1, frame);
}

std::vector<Datagram> fec_packets_at(uint32_t index, uint16_t distance, const std::vector<uint8_t> &frame,
                                     uint32_t percent)
{
    std::vector<Datagram> packets;
    const size_t count = packetize_fec(index, distance, frame.data(), frame.size(), percent,
                                       [&packets](uint8_t *data, size_t size) {
                                           packets.emplace_back(data, data + size);
                                       });
    CHECK(count == packets.size());
    return packets;
}

std::vector<Datagram> fec_packets(uint32_t index, bool keyframe, const std::vector<uint8_t> &frame, uint32_t percent)
{
    return fec_packets_at(index, keyframe ? 0 : 1, frame, percent);
}

// 把一批包喂进去，返回交付出来的帧。
std::vector<AssembledFrame> feed(FrameAssembler &assembler, const std::vector<Datagram> &packets)
{
    std::vector<AssembledFrame> frames;
    for (const Datagram &packet : packets) {
        AssembledFrame frame;
        if (assembler.push(packet.data(), packet.size(), frame)) {
            frames.push_back(std::move(frame));
        }
    }
    return frames;
}

void test_sizes()
{
    // 边界大小：1 字节、刚好一个包、多一个字节、刚好两个包、一个大关键帧。
    const size_t sizes[] = {1, kMaxVideoPayload - 1, kMaxVideoPayload, kMaxVideoPayload + 1, 2 * kMaxVideoPayload,
                            110000};
    FrameAssembler assembler;
    uint32_t index = 0;
    for (const size_t size : sizes) {
        const std::vector<uint8_t> frame = make_frame(size, index + 1);
        const std::vector<Datagram> packets = packetize(index, index == 0, frame);
        CHECK(packets.size() == (size + kMaxVideoPayload - 1) / kMaxVideoPayload);
        for (const Datagram &packet : packets) {
            CHECK(packet.size() <= kMaxDatagram - kAeadOverhead);
            CHECK(packet[0] >= 128 && packet[0] <= 191); // RFC 9443：不会被当成 QUIC
            PacketType type{};
            CHECK(classify(packet.data(), packet.size(), type) && type == PacketType::video);
        }
        const std::vector<AssembledFrame> frames = feed(assembler, packets);
        CHECK(frames.size() == 1);
        if (frames.size() == 1) {
            CHECK(frames[0].index == index);
            CHECK(frames[0].keyframe == (index == 0));
            CHECK(frames[0].data == frame);
        }
        ++index;
    }
    CHECK(assembler.frames_lost() == 0);
    CHECK(assembler.packets_invalid() == 0);
    CHECK(!assembler.needs_refresh());

    // 空帧和过大的帧不发。
    const uint8_t byte = 0;
    int sent = 0;
    CHECK(!packetize_video(0, 0, &byte, 0, [&sent](const uint8_t *, size_t) { ++sent; }));
    CHECK(sent == 0);
}

void test_reorder_and_duplicates()
{
    const std::vector<uint8_t> frame = make_frame(50000, 7);
    std::vector<Datagram> packets = packetize(0, true, frame);
    std::mt19937 rng(99);
    std::shuffle(packets.begin(), packets.end(), rng);
    // 每个包再重复一遍。
    std::vector<Datagram> doubled;
    for (const Datagram &packet : packets) {
        doubled.push_back(packet);
        doubled.push_back(packet);
    }
    FrameAssembler assembler;
    const std::vector<AssembledFrame> frames = feed(assembler, doubled);
    CHECK(frames.size() == 1);
    CHECK(frames.size() == 1 && frames[0].data == frame);
    CHECK(assembler.frames_delivered() == 1);
}

void test_first_frame_must_be_keyframe()
{
    FrameAssembler assembler;
    uint32_t good = 0;
    CHECK(assembler.needs_refresh() && !assembler.last_good(good));
    // 中途加入：先收到的是非关键帧，不能交付。
    CHECK(feed(assembler, packetize(5, false, make_frame(3000, 1))).empty());
    CHECK(assembler.needs_refresh() && !assembler.last_good(good));
    CHECK(feed(assembler, packetize(6, true, make_frame(3000, 2))).size() == 1);
    CHECK(!assembler.needs_refresh() && assembler.last_good(good) && good == 6);
    CHECK(feed(assembler, packetize(7, false, make_frame(3000, 3))).size() == 1);
    CHECK(assembler.last_good(good) && good == 7);
}

void test_loss_then_recovery()
{
    FrameAssembler assembler;
    CHECK(feed(assembler, packetize(0, true, make_frame(4000, 1))).size() == 1);

    // 第 1 帧丢一个包。
    std::vector<Datagram> lossy = packetize(1, false, make_frame(4000, 2));
    lossy.erase(lossy.begin() + 1);
    CHECK(feed(assembler, lossy).empty());
    CHECK(!assembler.needs_refresh()); // 还不知道丢了，可能只是没到

    // 第 2 帧到齐：第 1 帧确定没了，第 2 帧缺参考也解不了。
    CHECK(feed(assembler, packetize(2, false, make_frame(4000, 3))).empty());
    CHECK(assembler.needs_refresh());
    CHECK(assembler.frames_lost() == 2);
    // 手里最新的好画面还是第 0 帧：求救时带上它。
    uint32_t good = 99;
    CHECK(assembler.last_good(good) && good == 0);

    // 第 1 帧迟到的包不该再起作用。
    CHECK(feed(assembler, packetize(1, false, make_frame(4000, 2))).empty());

    // 后面一帧接一帧依赖下去的帧继续被扔掉，直到关键帧。
    CHECK(feed(assembler, packetize(3, false, make_frame(4000, 4))).empty());
    CHECK(assembler.frames_lost() == 3);
    const std::vector<AssembledFrame> frames = feed(assembler, packetize(4, true, make_frame(9000, 5)));
    CHECK(frames.size() == 1 && frames[0].index == 4 && frames[0].keyframe && frames[0].ref_distance == 0);
    CHECK(!assembler.needs_refresh());
    CHECK(feed(assembler, packetize(5, false, make_frame(4000, 6))).size() == 1);
    CHECK(assembler.frames_delivered() == 3);
}

void test_interleaved_frames()
{
    // 两帧的包交错到达（前一帧的最后一个包排在后一帧的第一个包后面）。
    FrameAssembler assembler;
    CHECK(feed(assembler, packetize(0, true, make_frame(3000, 1))).size() == 1);
    const std::vector<uint8_t> a = make_frame(3000, 2);
    const std::vector<uint8_t> b = make_frame(3000, 3);
    const std::vector<Datagram> pa = packetize(1, false, a);
    const std::vector<Datagram> pb = packetize(2, false, b);
    CHECK(pa.size() == 3 && pb.size() == 3);
    const std::vector<AssembledFrame> frames = feed(assembler, {pa[0], pa[1], pb[0], pa[2], pb[1], pb[2]});
    CHECK(frames.size() == 2);
    CHECK(frames.size() == 2 && frames[0].data == a && frames[1].data == b);
    CHECK(assembler.frames_lost() == 0);
}

void test_index_wraparound()
{
    FrameAssembler assembler;
    CHECK(feed(assembler, packetize(0xfffffffeu, true, make_frame(2000, 1))).size() == 1);
    CHECK(feed(assembler, packetize(0xffffffffu, false, make_frame(2000, 2))).size() == 1);
    const std::vector<AssembledFrame> frames = feed(assembler, packetize(0, false, make_frame(2000, 3)));
    CHECK(frames.size() == 1 && frames[0].index == 0);
    CHECK(assembler.frames_lost() == 0 && !assembler.needs_refresh());
    // 恢复帧依赖的帧在回绕的另一边也认得出来：第 2 帧依赖 0xffffffff（距离 3）。
    CHECK(feed(assembler, packetize_at(2, 3, make_frame(2000, 4))).size() == 1);
    CHECK(assembler.frames_lost() == 1);
}

void test_garbage()
{
    FrameAssembler assembler;
    AssembledFrame frame;
    const std::vector<Datagram> good = packetize(0, true, make_frame(3000, 1));

    // 太短、首字节不是媒体包（QUIC 长包头是 0xc0 起）。
    CHECK(!assembler.push(good[0].data(), 5, frame));
    Datagram quic = good[0];
    quic[0] = 0xc3;
    CHECK(!assembler.push(quic.data(), quic.size(), frame));
    PacketType type{};
    CHECK(!classify(quic.data(), quic.size(), type));

    // 包头里的数对不上：关键帧却说自己依赖别的帧、包序号越界、负载长度不对。
    Datagram bad = good[0];
    bad[9] = static_cast<uint8_t>(bad[9] + 1);
    CHECK(!assembler.push(bad.data(), bad.size(), frame));
    bad = good[0];
    bad[6] = 0xff;
    CHECK(!assembler.push(bad.data(), bad.size(), frame));
    bad = good[0];
    bad.pop_back();
    CHECK(!assembler.push(bad.data(), bad.size(), frame));
    // 声称帧有 4 GB。
    bad = good[0];
    bad[10] = bad[11] = bad[12] = bad[13] = 0xff;
    CHECK(!assembler.push(bad.data(), bad.size(), frame));
    CHECK(assembler.packets_invalid() == 6);

    // 随机字节不能让它崩，也不该凑出帧来。
    std::mt19937 rng(1234);
    for (int i = 0; i < 20000; ++i) {
        Datagram noise(rng() % 64);
        for (uint8_t &byte : noise) {
            byte = static_cast<uint8_t>(rng());
        }
        if (!noise.empty() && i % 2 == 0) {
            noise[0] = 0x80; // 一半伪装成视频包
        }
        CHECK(!assembler.push(noise.data(), noise.size(), frame));
    }

    // 折腾完之后正常的包照样能用。
    CHECK(feed(assembler, good).size() == 1);

    // 同一帧的包，参考距离必须一致：对不上的那个包不要，别的照常拼。
    const std::vector<uint8_t> next = make_frame(3000, 2);
    const std::vector<Datagram> right = packetize_at(1, 1, next);
    const std::vector<Datagram> wrong = packetize_at(1, 2, next);
    const uint64_t invalid_before = assembler.packets_invalid();
    CHECK(feed(assembler, {right[0], wrong[1]}).empty());
    CHECK(assembler.packets_invalid() == invalid_before + 1);
    const std::vector<AssembledFrame> frames = feed(assembler, {right[1], right[2]});
    CHECK(frames.size() == 1 && frames[0].data == next && frames[0].ref_distance == 1);

    // 不是关键帧、却说自己谁也不依赖（距离 0）：坏包。
    bad = right[0];
    bad[2] = bad[3] = bad[4] = 0;
    bad[5] = 2; // 换成第 2 帧
    bad[8] = bad[9] = 0;
    CHECK(!assembler.push(bad.data(), bad.size(), frame));
    CHECK(assembler.packets_invalid() == invalid_before + 2);
}

void test_frame_meta()
{
    VideoFrameMeta meta;
    meta.codec = 2;
    meta.reference_window = 8;
    meta.encoded_us = 0x0123456789abcdefLL;
    meta.present_to_captured_us = 140;
    meta.captured_to_converted_us = 0xfffffffeu;
    meta.converted_to_encoded_us = 7200;
    uint8_t buffer[kVideoFrameMetaSize];
    write_frame_meta(meta, buffer);

    VideoFrameMeta out;
    CHECK(read_frame_meta(buffer, sizeof(buffer), out));
    CHECK(out.codec == 2 && out.reference_window == 8 && out.encoded_us == meta.encoded_us
          && out.present_to_captured_us == 140 && out.captured_to_converted_us == 0xfffffffeu
          && out.converted_to_encoded_us == 7200);
    CHECK(!read_frame_meta(buffer, sizeof(buffer) - 1, out));

    // "发得出恢复帧"那一位：不说就是发不出；只认 bit 0，别的位（保留）不管填了什么都不当成它。
    CHECK(!out.recovery && buffer[2] == 0 && buffer[3] == 0);
    meta.recovery = true;
    write_frame_meta(meta, buffer);
    CHECK(buffer[2] == 0x01 && read_frame_meta(buffer, sizeof(buffer), out) && out.recovery);
    CHECK(out.codec == 2 && out.reference_window == 8 && out.encoded_us == meta.encoded_us);
    buffer[2] = 0xfe;
    CHECK(read_frame_meta(buffer, sizeof(buffer), out) && !out.recovery);
    buffer[2] = 0xff;
    CHECK(read_frame_meta(buffer, sizeof(buffer), out) && out.recovery);

    // 窗口那一栏是 0（不该出现）时读成 1：解码端至少要留得住上一帧。
    buffer[1] = 0;
    CHECK(read_frame_meta(buffer, sizeof(buffer), out) && out.reference_window == 1);
}

void test_reports()
{
    ClientReport client;
    client.client_id = 0xdeadbeef;
    client.refresh_request = 7;
    client.have_last_good = true;
    client.last_good = 0xfffffff0u;
    client.client_time_us = 1234567890123LL;
    client.loss_permille = 37;
    uint8_t buffer[64] = {};
    write_client_report(client, buffer);

    // 首字节落在媒体包的范围里，而且认得出类型。
    PacketType type{};
    CHECK(classify(buffer, kClientReportSize, type) && type == PacketType::client_report);

    ClientReport client_out;
    CHECK(parse_client_report(buffer, kClientReportSize, client_out));
    CHECK(client_out.version == kProtocolVersion && client_out.client_id == 0xdeadbeef
          && client_out.refresh_request == 7 && client_out.client_time_us == 1234567890123LL
          && client_out.loss_permille == 37 && client_out.have_last_good && client_out.last_good == 0xfffffff0u);
    CHECK(parse_client_report(buffer, sizeof(buffer), client_out)); // 尾部多出来的字节不碍事
    CHECK(!parse_client_report(buffer, kClientReportSize - 1, client_out));

    // 别的版本发来的：只有前 24 字节的布局是说好的。读得出版本号（好回一句"版本对不上"），后面的不认。
    uint8_t other_version[24];
    std::memcpy(other_version, buffer, sizeof(other_version));
    other_version[2] = 0;
    other_version[3] = 2;
    client_out = {};
    CHECK(parse_client_report(other_version, sizeof(other_version), client_out));
    CHECK(client_out.version == 2 && client_out.client_id == 0xdeadbeef && client_out.refresh_request == 7
          && !client_out.have_last_good && client_out.last_good == 0);
    CHECK(!parse_client_report(other_version, sizeof(other_version) - 1, client_out));

    // 手里没有好画面（只能要关键帧）时，"最新的好帧"那一栏不作数。
    client.have_last_good = false;
    write_client_report(client, buffer);
    CHECK(parse_client_report(buffer, kClientReportSize, client_out));
    CHECK(!client_out.have_last_good && client_out.last_good == 0 && client_out.refresh_request == 7);

    HostReport host_out;
    CHECK(!parse_host_report(buffer, sizeof(buffer), host_out)); // 类型不对

    // 编号为 0 的不收。
    client.client_id = 0;
    write_client_report(client, buffer);
    CHECK(!parse_client_report(buffer, kClientReportSize, client_out));

    HostReport host;
    host.client_id = 42;
    host.client_time_us = -5; // 时钟的起点不保证是正的
    host.host_time_us = 99887766554433LL;
    host.stream_id = 0xa1b2c3d4;
    write_host_report(host, buffer);
    CHECK(classify(buffer, kHostReportSize, type) && type == PacketType::host_report);
    CHECK(parse_host_report(buffer, kHostReportSize, host_out));
    CHECK(host_out.version == kProtocolVersion && host_out.client_id == 42 && host_out.client_time_us == -5
          && host_out.host_time_us == 99887766554433LL && host_out.stream_id == 0xa1b2c3d4);
    CHECK(!parse_host_report(buffer, kHostReportSize - 1, host_out));
    CHECK(!parse_client_report(buffer, kHostReportSize, client_out));

    // report 不是视频包，喂给重组器只会被当成坏包。
    FrameAssembler assembler;
    AssembledFrame frame;
    CHECK(!assembler.push(buffer, kHostReportSize, frame));
    CHECK(assembler.packets_invalid() == 1);

    // 还没定义的类型不认（0x85=input、0x86=input_ack、0x87=audio 已定义）。
    buffer[0] = 0x88;
    CHECK(!classify(buffer, kHostReportSize, type));
}

void test_clock_sync()
{
    ClockSync clock;
    CHECK(!clock.valid() && clock.offset_us() == 0 && clock.last_rtt_us() == -1);

    // 对端时钟比本地快 1 000 000 us。去程 300、回程 100：不对称，估出来的差偏 100。
    const int64_t offset = 1000000;
    CHECK(clock.add(1000, 1000 + 300 + offset, 1400));
    CHECK(clock.valid() && clock.last_rtt_us() == 400);
    CHECK(clock.offset_us() == offset + 100);

    // 来一个往返更短、而且对称的样本：改用它。
    CHECK(clock.add(5000, 5000 + 50 + offset, 5100));
    CHECK(clock.offset_us() == offset && clock.last_rtt_us() == 100);
    CHECK(clock.to_local(5050 + offset) == 5050);

    // 之后往返更长的样本不会把它顶掉，但 last_rtt 跟着最新的走。
    CHECK(clock.add(9000, 9000 + 4000 + offset, 14000));
    CHECK(clock.offset_us() == offset && clock.last_rtt_us() == 5000);

    // 回包比发包还早：不要。
    CHECK(!clock.add(20000, 0, 19999));
    CHECK(clock.last_rtt_us() == 5000);

    // 好样本滑出窗口之后就不再用它：时钟差会漂，旧样本不能一直信。
    for (size_t i = 0; i < ClockSync::kWindow; ++i) {
        const int64_t sent = 100000 + static_cast<int64_t>(i) * 1000;
        CHECK(clock.add(sent, sent + 400 + offset + 77, sent + 800));
    }
    CHECK(clock.offset_us() == offset + 77);
}

// ---- 等重传 ----

struct NackRecord {
    uint32_t frame = 0;
    std::vector<uint16_t> packets;
};

std::vector<NackRecord> nacks_at(FrameAssembler &assembler, int64_t now_us)
{
    std::vector<NackRecord> out;
    assembler.collect_nacks(now_us, 3000, 20000, [&out](uint32_t frame, const std::vector<uint16_t> &packets) {
        out.push_back({frame, packets});
    });
    return out;
}

std::vector<AssembledFrame> drain(FrameAssembler &assembler, int64_t now_us)
{
    std::vector<AssembledFrame> frames;
    AssembledFrame frame;
    while (assembler.poll(now_us, frame)) {
        frames.push_back(std::move(frame));
    }
    return frames;
}

void add_all(FrameAssembler &assembler, const std::vector<Datagram> &packets, int64_t now_us)
{
    for (const Datagram &packet : packets) {
        assembler.add(packet.data(), packet.size(), now_us);
    }
}

void test_retransmission()
{
    FrameAssembler assembler;
    assembler.set_max_wait_us(100000);
    add_all(assembler, packetize(0, true, make_frame(3000, 1)), 0);
    CHECK(drain(assembler, 0).size() == 1);
    CHECK(!assembler.waiting());

    // 第 1 帧中间的包丢了。
    const std::vector<uint8_t> a = make_frame(3000, 2);
    const std::vector<uint8_t> b = make_frame(3000, 3);
    const std::vector<Datagram> pa = packetize(1, false, a);
    add_all(assembler, {pa[0], pa[2]}, 1000);
    CHECK(drain(assembler, 1000).empty());
    CHECK(assembler.waiting());

    // 刚发现缺包时先不催（可能只是乱序），过了 grace 才催，而且只催缺的那个包。
    CHECK(nacks_at(assembler, 1000).empty());
    CHECK(nacks_at(assembler, 2000).empty());
    std::vector<NackRecord> nacks = nacks_at(assembler, 4500);
    CHECK(nacks.size() == 1 && nacks[0].frame == 1 && nacks[0].packets == std::vector<uint16_t>{1});
    // 催过之后要隔一阵才再催。
    CHECK(nacks_at(assembler, 6000).empty());

    // 第 2 帧到齐了，但要等第 1 帧：不能越过去交付。
    add_all(assembler, packetize(2, false, b), 17000);
    CHECK(drain(assembler, 17000).empty());
    CHECK(!assembler.needs_refresh());
    nacks = nacks_at(assembler, 25000);
    CHECK(nacks.size() == 1 && nacks[0].frame == 1 && nacks[0].packets == std::vector<uint16_t>{1});

    // 重传的包到了：两帧按顺序交付，没有丢帧，不需要关键帧。
    add_all(assembler, {pa[1]}, 30000);
    const std::vector<AssembledFrame> frames = drain(assembler, 30000);
    CHECK(frames.size() == 2);
    CHECK(frames.size() == 2 && frames[0].index == 1 && frames[0].data == a && frames[1].index == 2
          && frames[1].data == b);
    CHECK(assembler.frames_lost() == 0 && !assembler.needs_refresh() && !assembler.waiting());
    CHECK(assembler.nacks_sent() == 2);
    CHECK(nacks_at(assembler, 60000).empty());
}

void test_tail_loss()
{
    // 一帧最后的包丢了，后面又没有别的帧：看不出"被越过去"，要靠"很久没来新包"发现。
    FrameAssembler assembler;
    assembler.set_max_wait_us(100000);
    const std::vector<uint8_t> key = make_frame(5000, 1);
    const std::vector<Datagram> packets = packetize(0, true, key);
    CHECK(packets.size() == 5);
    add_all(assembler, {packets[0], packets[1], packets[2]}, 1000);
    CHECK(nacks_at(assembler, 1000).empty());
    CHECK(nacks_at(assembler, 10000).empty()); // 还不算"很久"
    CHECK(nacks_at(assembler, 16000).empty()); // 这次才发现，开始计 grace
    const std::vector<NackRecord> nacks = nacks_at(assembler, 19500);
    CHECK(nacks.size() == 1 && nacks[0].frame == 0 && nacks[0].packets == (std::vector<uint16_t>{3, 4}));
    add_all(assembler, {packets[3], packets[4]}, 22000);
    const std::vector<AssembledFrame> frames = drain(assembler, 22000);
    CHECK(frames.size() == 1 && frames[0].data == key);
}

void test_whole_frame_missing()
{
    // 只有一个包的小帧整个丢了：从帧序号的空缺看出来，催"整帧"。
    FrameAssembler assembler;
    assembler.set_max_wait_us(100000);
    add_all(assembler, packetize(0, true, make_frame(3000, 1)), 0);
    CHECK(drain(assembler, 0).size() == 1);

    const std::vector<uint8_t> small = make_frame(200, 2);
    const std::vector<uint8_t> next = make_frame(300, 3);
    add_all(assembler, packetize(2, false, next), 1000);
    CHECK(drain(assembler, 1000).empty());
    CHECK(nacks_at(assembler, 1000).empty());
    const std::vector<NackRecord> nacks = nacks_at(assembler, 4500);
    CHECK(nacks.size() == 1 && nacks[0].frame == 1 && nacks[0].packets.empty());

    add_all(assembler, packetize(1, false, small), 9000);
    const std::vector<AssembledFrame> frames = drain(assembler, 9000);
    CHECK(frames.size() == 2);
    CHECK(frames.size() == 2 && frames[0].data == small && frames[1].data == next);
    CHECK(assembler.frames_lost() == 0);
}

void test_wait_gives_up()
{
    FrameAssembler assembler;
    assembler.set_max_wait_us(100000);
    add_all(assembler, packetize(0, true, make_frame(3000, 1)), 0);
    CHECK(drain(assembler, 0).size() == 1);

    const std::vector<Datagram> pa = packetize(1, false, make_frame(3000, 2));
    add_all(assembler, {pa[0]}, 1000);
    add_all(assembler, packetize(2, false, make_frame(3000, 3)), 10000);
    CHECK(drain(assembler, 60000).empty());
    CHECK(!assembler.needs_refresh());

    // 同一帧最多催 4 次。
    int nack_count = 0;
    for (int64_t t = 10000; t < 109000; t += 1000) {
        nack_count += static_cast<int>(nacks_at(assembler, t).size());
    }
    CHECK(nack_count == 4);

    // 等够了还没来：放弃第 1 帧；第 2 帧缺参考帧也没法用。该求救了。
    CHECK(drain(assembler, 110001).empty());
    CHECK(assembler.needs_refresh());
    CHECK(assembler.frames_lost() == 2);
    // 迟到的重传包没用了。
    add_all(assembler, {pa[1], pa[2]}, 120000);
    CHECK(drain(assembler, 120000).empty());
    // 之后到的、依赖丢掉的帧的帧不催重传（补齐了也解不了）。
    const std::vector<Datagram> pc = packetize(3, false, make_frame(3000, 4));
    add_all(assembler, {pc[0], pc[2]}, 130000);
    CHECK(nacks_at(assembler, 131000).empty() && nacks_at(assembler, 140000).empty());

    const std::vector<uint8_t> key = make_frame(4000, 5);
    add_all(assembler, packetize(4, true, key), 150000);
    const std::vector<AssembledFrame> frames = drain(assembler, 150000);
    CHECK(frames.size() == 1 && frames[0].keyframe && frames[0].data == key);
    CHECK(!assembler.needs_refresh());
}

void test_keyframe_does_not_wait()
{
    // 关键帧不依赖前面的帧，到齐了就交付，不等前面缺包的那一帧。
    FrameAssembler assembler;
    assembler.set_max_wait_us(100000);
    add_all(assembler, packetize(0, true, make_frame(3000, 1)), 0);
    CHECK(drain(assembler, 0).size() == 1);
    const std::vector<Datagram> pa = packetize(1, false, make_frame(3000, 2));
    add_all(assembler, {pa[0]}, 1000);
    add_all(assembler, packetize(2, true, make_frame(3000, 3)), 2000);
    const std::vector<AssembledFrame> frames = drain(assembler, 2000);
    CHECK(frames.size() == 1 && frames[0].index == 2);
    CHECK(assembler.frames_lost() == 1 && !assembler.needs_refresh() && !assembler.waiting());
}

void test_incomplete_keyframe_is_kept()
{
    // 流的第一个关键帧缺了一个包，后面的小帧先到齐了：不能因此把关键帧扔了，要等它的重传。
    FrameAssembler assembler;
    assembler.set_max_wait_us(100000);
    const std::vector<uint8_t> key = make_frame(5000, 1);
    const std::vector<uint8_t> a = make_frame(300, 2);
    const std::vector<Datagram> pk = packetize(0, true, key);
    add_all(assembler, {pk[0], pk[1], pk[3], pk[4]}, 1000);
    add_all(assembler, packetize(1, false, a), 17000);
    CHECK(drain(assembler, 17000).empty());
    CHECK(assembler.frames_lost() == 0);
    CHECK(nacks_at(assembler, 17000).empty()); // 这次才发现，开始计 grace
    const std::vector<NackRecord> nacks = nacks_at(assembler, 21000);
    CHECK(nacks.size() == 1 && nacks[0].frame == 0 && nacks[0].packets == std::vector<uint16_t>{2});
    add_all(assembler, {pk[2]}, 25000);
    const std::vector<AssembledFrame> frames = drain(assembler, 25000);
    CHECK(frames.size() == 2);
    CHECK(frames.size() == 2 && frames[0].data == key && frames[1].data == a);
    CHECK(assembler.frames_lost() == 0 && !assembler.needs_refresh());

    // 关键帧一直补不齐：等够了就放弃，后面的帧算丢。
    FrameAssembler other;
    other.set_max_wait_us(100000);
    add_all(other, {pk[0], pk[1], pk[3], pk[4]}, 1000);
    add_all(other, packetize(1, false, a), 17000);
    CHECK(drain(other, 116999).empty() && other.frames_lost() == 0);
    CHECK(drain(other, 117000).empty());
    // 流还没开始（一帧都没交付过），前面缺了几帧无从知道，只数得出手里这个解不了的帧。
    CHECK(other.frames_lost() == 1 && other.needs_refresh() && !other.waiting());
}

void test_reordering_is_not_nacked()
{
    // 包只是乱序、很快就到齐：一次都不该催。
    FrameAssembler assembler;
    assembler.set_max_wait_us(100000);
    add_all(assembler, packetize(0, true, make_frame(3000, 1)), 0);
    CHECK(drain(assembler, 0).size() == 1);
    const std::vector<Datagram> pa = packetize(1, false, make_frame(5000, 2));
    add_all(assembler, {pa[0], pa[3], pa[4]}, 1000);
    CHECK(nacks_at(assembler, 1000).empty());
    add_all(assembler, {pa[2]}, 2000);
    CHECK(nacks_at(assembler, 2000).empty());
    add_all(assembler, {pa[1]}, 3000);
    CHECK(nacks_at(assembler, 3000).empty());
    CHECK(drain(assembler, 3000).size() == 1);
    CHECK(nacks_at(assembler, 50000).empty());
    CHECK(assembler.nacks_sent() == 0);
    // 乱序的包晚到了多久是量得出来的（从发现缺它的 1000 算起，最晚的一个在 3000 到）。
    CHECK(assembler.take_reorder_us() == 2000);
    CHECK(assembler.take_reorder_us() == 0);
}

void test_nack_packet()
{
    Nack nack;
    nack.client_id = 77;
    nack.frame_index = 0xfffffff0u;
    nack.packets = {0, 3, 65535};
    uint8_t buffer[kMaxNackSize];
    size_t size = write_nack(nack, buffer);
    CHECK(size == kNackHeaderSize + 6);
    PacketType type{};
    CHECK(classify(buffer, size, type) && type == PacketType::nack);
    Nack out;
    CHECK(parse_nack(buffer, size, out));
    CHECK(out.client_id == 77 && out.frame_index == 0xfffffff0u && out.packets == nack.packets);
    CHECK(!parse_nack(buffer, size - 1, out)); // 声称的包数比实际带的多
    CHECK(!parse_nack(buffer, kNackHeaderSize - 1, out));

    // 整帧。
    nack.packets.clear();
    size = write_nack(nack, buffer);
    CHECK(size == kNackHeaderSize && parse_nack(buffer, size, out) && out.packets.empty());

    // 太多的截到上限。
    nack.packets.assign(1000, 5);
    size = write_nack(nack, buffer);
    CHECK(size == kMaxNackSize && parse_nack(buffer, size, out) && out.packets.size() == kMaxNackPackets);

    // 重传用的单包生成，和整帧分包出来的一模一样。
    const std::vector<uint8_t> frame = make_frame(5000, 9);
    const std::vector<Datagram> all = packetize(12, true, frame);
    uint8_t one[kVideoHeaderSize + kMaxVideoPayload];
    CHECK(video_packet_count(frame.size()) == all.size());
    for (size_t i = 0; i < all.size(); ++i) {
        const size_t length = build_video_packet(12, 0, frame.data(), frame.size(), i, one);
        CHECK(length == all[i].size() && Datagram(one, one + length) == all[i]);
    }
    CHECK(build_video_packet(12, 0, frame.data(), frame.size(), all.size(), one) == 0);
    CHECK(build_video_packet(12, 0, frame.data(), 0, 0, one) == 0);
    // 参考距离也原样带着。
    const std::vector<Datagram> far = packetize_at(12, 300, frame);
    CHECK(build_video_packet(12, 300, frame.data(), frame.size(), 1, one) == far[1].size()
          && Datagram(one, one + far[1].size()) == far[1] && far[1] != all[1]);
}

// ---- 冗余包 ----

void test_fec_math()
{
    std::mt19937 rng(11);
    struct Case {
        size_t data;
        size_t parity;
        size_t lost;
    };
    const Case cases[] = {{1, 1, 1}, {2, 1, 1}, {5, 2, 2}, {30, 3, 3}, {30, 6, 1}, {128, 64, 64}, {100, 10, 10}};
    for (const Case &c : cases) {
        const size_t length = 300;
        // 分片不一样长：最后一个短。
        std::vector<std::vector<uint8_t>> data(c.data);
        for (size_t i = 0; i < c.data; ++i) {
            data[i].resize(i + 1 == c.data ? 77 : length);
            for (uint8_t &byte : data[i]) {
                byte = static_cast<uint8_t>(rng());
            }
        }
        std::vector<FecShard> shards(c.data);
        for (size_t i = 0; i < c.data; ++i) {
            shards[i] = {data[i].data(), data[i].size()};
        }
        std::vector<std::vector<uint8_t>> parity(c.parity, std::vector<uint8_t>(length));
        for (size_t j = 0; j < c.parity; ++j) {
            fec_encode(shards.data(), c.data, j, parity[j].data(), length);
        }

        // 随便丢 lost 个数据分片，随便挑 lost 个冗余分片来救。
        std::vector<size_t> order(c.data);
        for (size_t i = 0; i < c.data; ++i) {
            order[i] = i;
        }
        std::shuffle(order.begin(), order.end(), rng);
        std::vector<size_t> parity_order(c.parity);
        for (size_t j = 0; j < c.parity; ++j) {
            parity_order[j] = j;
        }
        std::shuffle(parity_order.begin(), parity_order.end(), rng);

        std::vector<std::vector<uint8_t>> recovered(c.lost);
        std::vector<FecMissing> missing(c.lost);
        for (size_t i = 0; i < c.lost; ++i) {
            const size_t index = order[i];
            shards[index].data = nullptr;
            recovered[i].assign(data[index].size(), 0xee);
            missing[i] = {index, recovered[i].data(), recovered[i].size()};
        }
        std::vector<FecShard> have(c.lost);
        std::vector<uint8_t> have_indices(c.lost);
        for (size_t i = 0; i < c.lost; ++i) {
            have[i] = {parity[parity_order[i]].data(), length};
            have_indices[i] = static_cast<uint8_t>(parity_order[i]);
        }
        CHECK(fec_recover(shards.data(), c.data, have.data(), have_indices.data(), c.lost, length, missing.data(),
                          c.lost));
        for (size_t i = 0; i < c.lost; ++i) {
            CHECK(recovered[i] == data[order[i]]);
        }
        // 冗余比缺的少：救不了，而且不动输出。
        if (c.lost > 1) {
            recovered[0].assign(recovered[0].size(), 0xee);
            CHECK(!fec_recover(shards.data(), c.data, have.data(), have_indices.data(), c.lost - 1, length,
                               missing.data(), c.lost));
            CHECK(recovered[0] == std::vector<uint8_t>(recovered[0].size(), 0xee));
        }
    }

    CHECK(fec_percent_for_loss(0) == 0);
    CHECK(fec_percent_for_loss(10) == 5);
    CHECK(fec_percent_for_loss(1000) == 50);
    CHECK(fec_percent_for_frame(0, 0, true, false) == 10);
    CHECK(fec_percent_for_frame(0, 1499999, false, true) == 10);
    CHECK(fec_percent_for_frame(0, 1500000, false, true) == 2);
    CHECK(fec_percent_for_frame(0, 1500000, false, false) == 0);
    CHECK(fec_percent_for_frame(3, 1500000, false, true) == 10);
    CHECK(fec_percent_for_frame(10, 1500000, false, false) == 5);
    CHECK(fec_percent_for_frame(0, 2000000, true, true) == 10);
    CHECK(fec_percent_for_frame(100, 0, true, true) == 32);
}

void test_fec_recovery()
{
    PacketType type{};
    {
        // 首份反馈到达前先发送约 90 个包的 IDR。即使无法 NACK，也应直接恢复首帧。
        FrameAssembler assembler;
        assembler.set_max_wait_us(6000);
        const auto idr = make_frame(kMaxVideoPayload * 89 + 500, 42);
        auto packets = packetize(0, true, idr);
        packets.erase(packets.begin() + 38);
        add_all(assembler, packets, 1000);
        CHECK(drain(assembler, 1000).empty());
        add_all(assembler, fec_packets(0, true, idr, fec_percent_for_frame(0, 0, true, false)), 1100);
        const auto recovered = drain(assembler, 1100);
        CHECK(recovered.size() == 1 && recovered[0].index == 0 && recovered[0].data == idr);
        CHECK(assembler.packets_recovered() == 1 && assembler.nacks_sent() == 0);
    }
    // 30 个包的帧，10% 冗余 = 3 个冗余包。
    const std::vector<uint8_t> frame = make_frame(kMaxVideoPayload * 29 + 500, 21);
    const std::vector<Datagram> data = packetize(0, true, frame);
    const std::vector<Datagram> parity = fec_packets(0, true, frame, 10);
    CHECK(data.size() == 30 && parity.size() == 3);
    CHECK(classify(parity[0].data(), parity[0].size(), type) && type == PacketType::video_fec);
    CHECK(parity[0].size() == kVideoHeaderSize + kMaxVideoPayload);
    CHECK(fec_packets(0, true, frame, 0).empty());
    CHECK(fec_packets(0, true, frame, 1).size() == 1); // 至少 1 个

    {
        // 丢 3 个数据包（包括最后那个短的），3 个冗余包都到：算得回来，不用催。
        FrameAssembler assembler;
        assembler.set_max_wait_us(100000);
        for (size_t i = 0; i < data.size(); ++i) {
            if (i != 0 && i != 17 && i != 29) {
                assembler.add(data[i].data(), data[i].size(), 1000);
            }
        }
        CHECK(drain(assembler, 1000).empty());
        add_all(assembler, {parity[0], parity[1]}, 1100);
        CHECK(drain(assembler, 1100).empty());
        add_all(assembler, {parity[2]}, 1200);
        const std::vector<AssembledFrame> frames = drain(assembler, 1200);
        CHECK(frames.size() == 1 && frames[0].keyframe && frames[0].data == frame);
        CHECK(assembler.packets_recovered() == 3 && assembler.nacks_sent() == 0);
        CHECK(nacks_at(assembler, 50000).empty());
    }
    {
        // 冗余包先到、数据包后到（乱序）也一样；多余的重复包不碍事。
        FrameAssembler assembler;
        add_all(assembler, {parity[2], parity[0], parity[0]}, 1000);
        for (size_t i = 0; i < data.size(); ++i) {
            if (i != 5 && i != 6) {
                assembler.add(data[i].data(), data[i].size(), 1000);
                assembler.add(data[i].data(), data[i].size(), 1000);
            }
        }
        const std::vector<AssembledFrame> frames = drain(assembler, 1000);
        CHECK(frames.size() == 1 && frames[0].data == frame);
        CHECK(assembler.packets_recovered() == 2);
        add_all(assembler, {parity[1], data[5]}, 2000); // 迟到的
        CHECK(drain(assembler, 2000).empty() && assembler.packets_invalid() == 0);
    }
    {
        // 丢了 4 个、只有 3 个冗余：算不回来，催重传；冗余包到了说明数据包都发完了，帧尾丢的也马上算缺。
        FrameAssembler assembler;
        assembler.set_max_wait_us(100000);
        for (size_t i = 0; i < data.size(); ++i) {
            if (i != 3 && i != 4 && i != 28 && i != 29) {
                assembler.add(data[i].data(), data[i].size(), 1000);
            }
        }
        add_all(assembler, parity, 1000);
        CHECK(drain(assembler, 1000).empty());
        CHECK(nacks_at(assembler, 1000).empty());
        const std::vector<NackRecord> nacks = nacks_at(assembler, 4500);
        CHECK(nacks.size() == 1 && nacks[0].packets == (std::vector<uint16_t>{3, 4, 28, 29}));
        // 重传只回来了一个：剩下 3 个正好够冗余包算。
        add_all(assembler, {data[28]}, 6000);
        const std::vector<AssembledFrame> frames = drain(assembler, 6000);
        CHECK(frames.size() == 1 && frames[0].data == frame);
        CHECK(assembler.packets_recovered() == 3);
    }
    {
        // 只有一个包的小帧：冗余包和它一样长，数据包丢了靠冗余包就行。
        const std::vector<uint8_t> small = make_frame(200, 22);
        const std::vector<Datagram> small_parity = fec_packets(0, true, small, 5);
        CHECK(small_parity.size() == 1 && small_parity[0].size() == kVideoHeaderSize + 200);
        FrameAssembler assembler;
        add_all(assembler, small_parity, 1000);
        const std::vector<AssembledFrame> frames = drain(assembler, 1000);
        CHECK(frames.size() == 1 && frames[0].data == small);
    }
    {
        // 大帧分成几块：300 个包 = 3 块，每块 100 个包、20 个冗余。每块丢 20 个都救得回来。
        const std::vector<uint8_t> big = make_frame(kMaxVideoPayload * 299 + 1, 23);
        const std::vector<Datagram> big_data = packetize(0, true, big);
        const std::vector<Datagram> big_parity = fec_packets(0, true, big, 20);
        CHECK(big_data.size() == 300 && big_parity.size() == 60);
        FrameAssembler assembler;
        for (size_t i = 0; i < big_data.size(); ++i) {
            if (i % 5 != 2) {
                assembler.add(big_data[i].data(), big_data[i].size(), 1000);
            }
        }
        add_all(assembler, big_parity, 1000);
        const std::vector<AssembledFrame> frames = drain(assembler, 1000);
        CHECK(frames.size() == 1 && frames[0].data == big);
        CHECK(assembler.packets_recovered() == 60);
    }
    {
        // 坏的冗余包：块号、冗余序号、长度对不上的都不要。
        FrameAssembler assembler;
        Datagram bad = parity[0];
        bad[6] = 1; // 这一帧只有一块
        assembler.add(bad.data(), bad.size(), 0);
        bad = parity[0];
        bad[7] = 64;
        assembler.add(bad.data(), bad.size(), 0);
        bad = parity[0];
        bad.pop_back();
        assembler.add(bad.data(), bad.size(), 0);
        CHECK(assembler.packets_invalid() == 3 && !assembler.waiting());
    }
}

void test_loss_meter()
{
    uint8_t header[kVideoHeaderSize] = {};
    set_packet_sequence(header, 0xfffe);
    CHECK(packet_sequence(header) == 0xfffe);

    // 每秒 1000 个包，序号从快回绕的地方开始，每 20 个丢 1 个：5%。
    LossMeter meter;
    CHECK(meter.permille() == 0);
    uint16_t sequence = 65000;
    int64_t now = 0;
    for (int i = 0; i < 3000; ++i, ++sequence, now += 1000) {
        if (i % 20 != 7) {
            meter.add(sequence, now);
        }
    }
    CHECK(meter.permille() >= 45 && meter.permille() <= 55);
    // 不丢了：过了 5 秒才降回 0。
    for (int i = 0; i < 3000; ++i, ++sequence, now += 1000) {
        meter.add(sequence, now);
    }
    CHECK(meter.permille() >= 45);
    for (int i = 0; i < 4000; ++i, ++sequence, now += 1000) {
        meter.add(sequence, now);
    }
    CHECK(meter.permille() == 0);
    // 乱序和重复不算丢。
    for (int i = 0; i < 3000; i += 2, sequence += 2, now += 2000) {
        meter.add(static_cast<uint16_t>(sequence + 1), now);
        meter.add(sequence, now);
        meter.add(sequence, now);
    }
    CHECK(meter.permille() == 0);
}

void test_net_sim_config()
{
    NetSimConfig config;
    std::string error;
    CHECK(parse_net_sim("", config, error) && !config.enabled());
    CHECK(parse_net_sim("loss=2.5,delay=20,jitter=10,dup=0.5,seed=7", config, error));
    CHECK(config.enabled() && config.loss_percent == 2.5 && config.dup_percent == 0.5 && config.delay_ms == 20
          && config.jitter_ms == 10 && config.seed == 7);
    CHECK(parse_net_sim("loss=0", config, error) && !config.enabled());
    CHECK(parse_net_sim("jitter=3", config, error) && config.enabled());
    CHECK(!parse_net_sim("loss", config, error));
    CHECK(!parse_net_sim("loss=abc", config, error));
    CHECK(!parse_net_sim("loss=-1", config, error));
    CHECK(!parse_net_sim("loss=101", config, error));
    CHECK(!parse_net_sim("delay=999999", config, error));
    CHECK(!parse_net_sim("speed=3", config, error));

    // 周期性断流。
    CHECK(parse_net_sim("delay=15,outage=60,period=2000", config, error));
    CHECK(config.enabled() && config.delay_ms == 15 && config.outage_ms == 60 && config.period_ms == 2000);
    CHECK(parse_net_sim("outage=200", config, error) && config.enabled() && config.period_ms == 1000);
    CHECK(parse_net_sim("period=500", config, error) && !config.enabled()); // 光有周期、不断，等于没开
    CHECK(!parse_net_sim("outage=1000", config, error));                    // 不能把整个周期都断掉
    CHECK(!parse_net_sim("outage=300,period=200", config, error));
}

// ---- 参考帧失效：越过丢掉的帧、去参考更早的帧 ----

const NackRecord *find_nack(const std::vector<NackRecord> &nacks, uint32_t frame)
{
    for (const NackRecord &nack : nacks) {
        if (nack.frame == frame) {
            return &nack;
        }
    }
    return nullptr;
}

void test_recovery_frame()
{
    FrameAssembler assembler;
    assembler.set_max_wait_us(100000);
    add_all(assembler, packetize(0, true, make_frame(3000, 1)), 0);
    add_all(assembler, packetize(1, false, make_frame(3000, 2)), 1000);
    add_all(assembler, packetize(2, false, make_frame(3000, 3)), 2000);
    CHECK(drain(assembler, 2000).size() == 3);
    uint32_t good = 99;
    CHECK(assembler.last_good(good) && good == 2);

    // 第 3 帧整个丢了，第 4 帧缺一个包：先催重传。
    const std::vector<Datagram> p4 = packetize(4, false, make_frame(3000, 5));
    add_all(assembler, {p4[0], p4[2]}, 4000);
    CHECK(drain(assembler, 4000).empty());
    CHECK(!assembler.needs_refresh()); // 还没到放弃的时候
    CHECK(nacks_at(assembler, 4000).empty());
    CHECK(!assembler.retransmission_overdue(4000, 5000)); // 发现缺了，但还没催：只是乱序的话它自己会到
    const std::vector<NackRecord> nacks = nacks_at(assembler, 7500);
    const NackRecord *whole = find_nack(nacks, 3);
    const NackRecord *partial = find_nack(nacks, 4);
    CHECK(nacks.size() == 2 && whole != nullptr && partial != nullptr);
    CHECK(whole != nullptr && whole->packets.empty());
    CHECK(partial != nullptr && partial->packets == std::vector<uint16_t>{1});

    // 第 3 帧一个包都没到，前后都是小帧：发送端会整帧重发，和缺了包的第 4 帧一样先等一等。
    // 等够了还没补齐，调用方就可以求救了（这时候帧还没算丢）。
    CHECK(!assembler.retransmission_overdue(7500, 5000));
    CHECK(!assembler.retransmission_overdue(12499, 5000));
    CHECK(assembler.retransmission_overdue(12500, 5000));
    CHECK(!assembler.needs_refresh() && assembler.last_good(good) && good == 2);

    // 第 5 帧到齐，它依赖第 4 帧：接着等。
    add_all(assembler, packetize(5, false, make_frame(3000, 6)), 20000);
    CHECK(drain(assembler, 20000).empty());

    // 恢复帧：第 6 帧，参考距离 4，依赖的是第 2 帧。到齐就交付，不等前面的；被越过去的 3、4、5 算丢。
    const std::vector<uint8_t> recovery = make_frame(9000, 7);
    add_all(assembler, packetize_at(6, 4, recovery), 30000);
    std::vector<AssembledFrame> frames = drain(assembler, 30000);
    CHECK(frames.size() == 1);
    CHECK(frames.size() == 1 && frames[0].index == 6 && !frames[0].keyframe && frames[0].ref_distance == 4
          && frames[0].data == recovery);
    CHECK(assembler.frames_lost() == 3 && !assembler.needs_refresh() && !assembler.waiting());
    CHECK(assembler.last_good(good) && good == 6);
    CHECK(!assembler.retransmission_overdue(40000, 5000));

    // 被越过去的帧，迟到的包不再起作用。
    add_all(assembler, {p4[1]}, 31000);
    add_all(assembler, packetize(3, false, make_frame(3000, 4)), 31000);
    CHECK(drain(assembler, 31000).empty() && !assembler.waiting());

    // 接着往下。依赖恢复帧的解得了；
    add_all(assembler, packetize(7, false, make_frame(3000, 8)), 32000);
    CHECK(drain(assembler, 32000).size() == 1);
    // 依赖被越过去的帧（第 4 帧）的解不了，轮到它就算丢；
    add_all(assembler, packetize_at(8, 4, make_frame(3000, 9)), 33000);
    CHECK(drain(assembler, 33000).empty());
    CHECK(assembler.frames_lost() == 4 && assembler.needs_refresh());
    CHECK(assembler.last_good(good) && good == 7);
    // 依赖更早的、交付过的帧（第 1 帧）的照样解得了。
    add_all(assembler, packetize_at(9, 8, make_frame(3000, 10)), 34000);
    frames = drain(assembler, 34000);
    CHECK(frames.size() == 1 && frames[0].index == 9 && frames[0].ref_distance == 8);
    CHECK(assembler.frames_lost() == 4 && !assembler.needs_refresh());

    // 恢复帧自己丢了包，靠冗余包算回来：冗余包上也带着参考距离，先到的是它也认得出这一帧依赖谁。
    const std::vector<uint8_t> second = make_frame(3000, 11);
    const std::vector<Datagram> data = packetize_at(12, 3, second);
    const std::vector<Datagram> parity = fec_packets_at(12, 3, second, 40);
    CHECK(data.size() == 3 && parity.size() == 2);
    add_all(assembler, {parity[1], data[0]}, 40000); // 缺两个数据包，只有一个冗余包：还不够
    CHECK(drain(assembler, 40000).empty());
    CHECK(assembler.rescue_pending()); // 救场的帧露面了，缺的只是它的包
    add_all(assembler, {data[2]}, 40500);
    frames = drain(assembler, 40500);
    CHECK(frames.size() == 1);
    CHECK(frames.size() == 1 && frames[0].index == 12 && frames[0].ref_distance == 3 && frames[0].data == second);
    CHECK(assembler.frames_lost() == 6 && assembler.packets_recovered() == 1);
    CHECK(!assembler.rescue_pending());

    // 算不算"救场的帧露面了"：接着上一帧的普通帧不算；依赖的帧没交付过的恢复帧不算；没到齐的关键帧算。
    const std::vector<Datagram> ordinary = packetize(13, false, make_frame(3000, 12));
    add_all(assembler, {ordinary[0]}, 41000);
    CHECK(!assembler.rescue_pending());
    const std::vector<Datagram> orphan = packetize_at(15, 5, make_frame(3000, 13)); // 依赖第 10 帧，没交付过
    add_all(assembler, {orphan[0]}, 42000);
    CHECK(!assembler.rescue_pending());
    const std::vector<Datagram> key = packetize(16, true, make_frame(3000, 14));
    add_all(assembler, {key[0]}, 43000);
    CHECK(assembler.rescue_pending());
    add_all(assembler, {key[1], key[2]}, 44000);
    frames = drain(assembler, 44000);
    CHECK(frames.size() == 1 && frames[0].index == 16 && frames[0].keyframe);
    CHECK(!assembler.rescue_pending() && !assembler.waiting());
}

void test_whole_frame_overdue()
{
    // 整帧一个包都没到，前后都是大帧（发送端不肯整帧重发的那种）：催的同时就算"多半补不回来"；
    // 之后它的包来了一部分，就按"到了一部分的帧"算。
    {
        FrameAssembler assembler;
        assembler.set_max_wait_us(100000);
        add_all(assembler, packetize(0, true, make_frame(12000, 1)), 0);
        CHECK(drain(assembler, 0).size() == 1);

        const std::vector<Datagram> p1 = packetize(1, false, make_frame(12000, 2));
        CHECK(p1.size() > kMaxWholeFrameResend);
        add_all(assembler, packetize(2, false, make_frame(12000, 3)), 2000);
        CHECK(drain(assembler, 2000).empty());
        CHECK(nacks_at(assembler, 2000).empty());
        CHECK(!assembler.retransmission_overdue(2000, 5000));
        const std::vector<NackRecord> nacks = nacks_at(assembler, 5000);
        CHECK(nacks.size() == 1 && nacks[0].frame == 1 && nacks[0].packets.empty());
        CHECK(assembler.retransmission_overdue(5000, 5000));

        // 它的包到了一个：现在知道它有几个包了，剩下的值得等一等（从第一次催算起）。
        add_all(assembler, {p1[0]}, 6000);
        CHECK(!assembler.retransmission_overdue(6000, 5000));
        CHECK(!assembler.retransmission_overdue(9999, 5000));
        CHECK(assembler.retransmission_overdue(10000, 5000));

        // 补齐了：两帧一起交付，一帧没丢。
        add_all(assembler, std::vector<Datagram>(p1.begin() + 1, p1.end()), 11000);
        CHECK(drain(assembler, 11000).size() == 2);
        CHECK(!assembler.retransmission_overdue(20000, 5000));
        CHECK(assembler.frames_lost() == 0 && !assembler.needs_refresh() && !assembler.waiting());
    }

    // 前后都是小帧：它多半也是小帧，发送端会整帧重发，和缺了包的帧一样等够了再算。
    {
        FrameAssembler assembler;
        assembler.set_max_wait_us(100000);
        add_all(assembler, packetize(0, true, make_frame(3000, 1)), 0);
        CHECK(drain(assembler, 0).size() == 1);
        add_all(assembler, packetize(2, false, make_frame(3000, 3)), 2000);
        CHECK(drain(assembler, 2000).empty());
        CHECK(nacks_at(assembler, 2000).empty());
        const std::vector<NackRecord> nacks = nacks_at(assembler, 5000);
        CHECK(nacks.size() == 1 && nacks[0].frame == 1 && nacks[0].packets.empty());
        CHECK(!assembler.retransmission_overdue(5000, 5000));
        CHECK(!assembler.retransmission_overdue(9999, 5000));
        CHECK(assembler.retransmission_overdue(10000, 5000));

        // 整帧重发到了：接上，没丢。
        add_all(assembler, packetize(1, false, make_frame(3000, 2)), 10500);
        CHECK(drain(assembler, 10500).size() == 2);
        CHECK(assembler.frames_lost() == 0 && !assembler.retransmission_overdue(20000, 5000));
    }

    // 有一边是大帧，就不当它是小帧：前面的（最后交付的那一帧）是大帧，或者后面的是大帧。
    for (const bool large_before : {true, false}) {
        FrameAssembler assembler;
        assembler.set_max_wait_us(100000);
        add_all(assembler, packetize(0, true, make_frame(large_before ? 12000 : 3000, 1)), 0);
        CHECK(drain(assembler, 0).size() == 1);
        add_all(assembler, packetize(2, false, make_frame(large_before ? 3000 : 12000, 3)), 2000);
        CHECK(nacks_at(assembler, 2000).empty());
        CHECK(nacks_at(assembler, 5000).size() == 1);
        CHECK(assembler.retransmission_overdue(5000, 5000));
    }

    // 连着几帧一个包都没到：看的是这一串前后最近的、见过的帧。前面那一帧还在手里（没到齐）时看它。
    {
        FrameAssembler assembler;
        assembler.set_max_wait_us(100000);
        add_all(assembler, packetize(0, true, make_frame(12000, 1)), 0);
        CHECK(drain(assembler, 0).size() == 1);
        const std::vector<Datagram> p1 = packetize(1, false, make_frame(3000, 2));
        add_all(assembler, {p1[0], p1[1]}, 1000); // 小帧，缺最后一个包
        add_all(assembler, packetize(5, false, make_frame(3000, 6)), 2000); // 2、3、4 一个包都没到
        CHECK(nacks_at(assembler, 2000).empty());
        CHECK(nacks_at(assembler, 5000).size() == 4);
        CHECK(!assembler.retransmission_overdue(5000, 5000));
        CHECK(assembler.retransmission_overdue(10000, 5000));
    }
}

void test_broken_chain()
{
    // 一帧没了，一环扣一环依赖它的帧都跟着解不了：不留、不催，轮到时算丢。
    FrameAssembler assembler;
    assembler.set_max_wait_us(100000);
    add_all(assembler, packetize(0, true, make_frame(3000, 1)), 0);
    CHECK(drain(assembler, 0).size() == 1);

    // 第 1 帧只到了一个包，一直没补齐；第 2、3 帧到齐了。
    const std::vector<Datagram> p1 = packetize(1, false, make_frame(3000, 2));
    add_all(assembler, {p1[0]}, 1000);
    add_all(assembler, packetize(2, false, make_frame(3000, 3)), 2000);
    add_all(assembler, packetize(3, false, make_frame(3000, 4)), 3000);
    CHECK(drain(assembler, 3000).empty());
    // 催的只有第 1 帧：第 2、3 帧已经到齐了。
    CHECK(nacks_at(assembler, 3000).empty());
    const std::vector<NackRecord> nacks = nacks_at(assembler, 6000);
    CHECK(nacks.size() == 1 && nacks[0].frame == 1 && nacks[0].packets == (std::vector<uint16_t>{1, 2}));
    // 到了一部分的帧，缺的包发送端会重发：催过之后等够了还没补齐，调用方才该求救。
    CHECK(!assembler.retransmission_overdue(6000, 5000));
    CHECK(!assembler.retransmission_overdue(10999, 5000));
    CHECK(assembler.retransmission_overdue(11000, 5000));
    CHECK(drain(assembler, 101999).empty() && assembler.frames_lost() == 0);
    // 等够了（从第 2 帧到齐算起）：第 1 帧放弃，第 2、3 帧跟着没了。
    CHECK(drain(assembler, 102000).empty());
    CHECK(assembler.frames_lost() == 3 && assembler.needs_refresh() && !assembler.waiting());

    // 之后到的、接着这条链的帧：不催，也不算"重传没等到"。
    const std::vector<Datagram> p4 = packetize(4, false, make_frame(3000, 5));
    add_all(assembler, {p4[0], p4[2]}, 110000);
    CHECK(nacks_at(assembler, 110000).empty() && nacks_at(assembler, 120000).empty());
    CHECK(assembler.nacks_sent() == 1); // 只有当初催第 1 帧的那一次
    CHECK(!assembler.retransmission_overdue(200000, 5000));
    CHECK(drain(assembler, 120000).empty() && assembler.frames_lost() == 4 && !assembler.waiting());

    // 手里最新的好画面一直是第 0 帧；依赖它的恢复帧一来就接上了。
    uint32_t good = 99;
    CHECK(assembler.last_good(good) && good == 0);
    add_all(assembler, packetize_at(6, 6, make_frame(5000, 6)), 130000);
    const std::vector<AssembledFrame> frames = drain(assembler, 130000);
    CHECK(frames.size() == 1 && frames[0].index == 6 && frames[0].ref_distance == 6);
    CHECK(assembler.frames_lost() == 5 && !assembler.needs_refresh());
}

void test_require_keyframe()
{
    // 解码器那边出了事：之前交付的帧不能再当参考，只有关键帧接得上。
    FrameAssembler assembler;
    assembler.set_max_wait_us(100000);
    add_all(assembler, packetize(0, true, make_frame(3000, 1)), 0);
    add_all(assembler, packetize(1, false, make_frame(3000, 2)), 1000);
    CHECK(drain(assembler, 1000).size() == 2);
    const std::vector<Datagram> p2 = packetize(2, false, make_frame(3000, 3));
    add_all(assembler, {p2[0]}, 2000); // 第 2 帧拼到一半
    CHECK(drain(assembler, 2000).empty() && !assembler.needs_refresh());

    assembler.require_keyframe();
    uint32_t good = 99;
    CHECK(assembler.needs_refresh() && !assembler.last_good(good));
    // 拼到一半的那一帧、后面依赖交付过的帧的帧，现在都解不了：不催，轮到就算丢。恢复帧也一样。
    CHECK(nacks_at(assembler, 30000).empty() && nacks_at(assembler, 60000).empty());
    add_all(assembler, {p2[1], p2[2]}, 61000);
    add_all(assembler, packetize(3, false, make_frame(3000, 4)), 62000);
    add_all(assembler, packetize_at(4, 3, make_frame(3000, 5)), 63000);
    CHECK(drain(assembler, 63000).empty());
    CHECK(assembler.frames_lost() == 3 && !assembler.waiting() && assembler.nacks_sent() == 0);

    // 关键帧来了才接上。
    add_all(assembler, packetize(5, true, make_frame(4000, 6)), 70000);
    CHECK(drain(assembler, 70000).size() == 1 && !assembler.needs_refresh());
    CHECK(assembler.last_good(good) && good == 5);
    // 关键帧之前的帧，解码器已经清掉了：依赖它们（这里是第 1 帧）的帧解不了。
    add_all(assembler, packetize_at(6, 5, make_frame(3000, 7)), 71000);
    CHECK(drain(assembler, 71000).empty() && assembler.needs_refresh());
    add_all(assembler, packetize_at(7, 2, make_frame(3000, 8)), 72000); // 依赖关键帧
    CHECK(drain(assembler, 72000).size() == 1 && !assembler.needs_refresh());
    CHECK(assembler.frames_lost() == 4);
}

void test_frames_behind_incomplete_keyframe()
{
    // 流刚开始：关键帧缺一个包，紧跟着的第 1 帧整个丢了，第 2 帧到齐了。
    // 关键帧还有希望，它后面的帧就都还有希望：三帧都该等到重传、按顺序交付。
    const std::vector<uint8_t> key = make_frame(5000, 1);
    const std::vector<uint8_t> a = make_frame(300, 2);
    const std::vector<uint8_t> b = make_frame(300, 3);
    const std::vector<Datagram> pk = packetize(0, true, key);
    {
        FrameAssembler assembler;
        assembler.set_max_wait_us(100000);
        add_all(assembler, {pk[0], pk[1], pk[3], pk[4]}, 1000);
        add_all(assembler, packetize(2, false, b), 2000);
        CHECK(drain(assembler, 2000).empty() && assembler.frames_lost() == 0 && assembler.waiting());
        CHECK(nacks_at(assembler, 2000).empty());
        const std::vector<NackRecord> nacks = nacks_at(assembler, 5500);
        const NackRecord *partial = find_nack(nacks, 0);
        const NackRecord *whole = find_nack(nacks, 1);
        CHECK(nacks.size() == 2 && partial != nullptr && whole != nullptr);
        CHECK(partial != nullptr && partial->packets == std::vector<uint16_t>{2});
        CHECK(whole != nullptr && whole->packets.empty());
        add_all(assembler, {pk[2]}, 9000);
        add_all(assembler, packetize(1, false, a), 9500);
        const std::vector<AssembledFrame> frames = drain(assembler, 9500);
        CHECK(frames.size() == 3);
        CHECK(frames.size() == 3 && frames[0].data == key && frames[1].data == a && frames[2].data == b);
        CHECK(assembler.frames_lost() == 0 && !assembler.needs_refresh());
    }
    {
        // 反过来：还没交付过帧时，排在关键帧前面的帧没希望（它依赖的帧我们没有），不留也不催；
        // 关键帧和它后面的帧照常等。
        FrameAssembler assembler;
        assembler.set_max_wait_us(100000);
        const std::vector<Datagram> p3 = packetize(3, false, make_frame(3000, 4));
        const std::vector<Datagram> p4 = packetize(4, true, key);
        add_all(assembler, {p3[0], p3[2]}, 1000);
        add_all(assembler, {p4[0], p4[1], p4[3], p4[4]}, 1500);
        CHECK(drain(assembler, 1500).empty() && assembler.frames_lost() == 1);
        CHECK(nacks_at(assembler, 1500).empty());
        const std::vector<NackRecord> nacks = nacks_at(assembler, 5000);
        CHECK(nacks.size() == 1 && nacks[0].frame == 4 && nacks[0].packets == std::vector<uint16_t>{2});
        add_all(assembler, {p3[1]}, 5500); // 迟到的也不要
        add_all(assembler, packetize(5, false, a), 6000);
        CHECK(drain(assembler, 6000).empty() && assembler.frames_lost() == 1);
        add_all(assembler, {p4[2]}, 8000);
        const std::vector<AssembledFrame> frames = drain(assembler, 8000);
        CHECK(frames.size() == 2);
        CHECK(frames.size() == 2 && frames[0].data == key && frames[1].data == a);
        CHECK(assembler.frames_lost() == 1 && !assembler.needs_refresh());
    }
}

void test_reference_history()
{
    // 记得住最近 64 帧里哪些交付过。依赖其中交付过的帧的解得了；再早的不认（参考帧窗口远小于这个数）。
    FrameAssembler assembler;
    CHECK(feed(assembler, packetize(0, true, make_frame(500, 1))).size() == 1);
    for (uint32_t index = 1; index <= 70; ++index) {
        CHECK(feed(assembler, packetize(index, false, make_frame(500, index + 1))).size() == 1);
    }
    // 第 71 帧依赖第 8 帧（比最新的一帧早 62 帧）。
    CHECK(feed(assembler, packetize_at(71, 63, make_frame(500, 100))).size() == 1);
    // 第 72 帧依赖第 7 帧（比最新的一帧早 64 帧，记不住了）：当解不了处理。
    CHECK(feed(assembler, packetize_at(72, 65, make_frame(500, 101))).empty());
    CHECK(assembler.frames_lost() == 1 && assembler.needs_refresh());
    CHECK(feed(assembler, packetize_at(73, 2, make_frame(500, 102))).size() == 1);
    CHECK(assembler.frames_lost() == 1 && !assembler.needs_refresh());

    // 中间丢过的帧不算交付过。
    FrameAssembler gaps;
    CHECK(feed(gaps, packetize(0, true, make_frame(500, 1))).size() == 1);
    CHECK(feed(gaps, packetize(1, false, make_frame(500, 2))).size() == 1);
    CHECK(feed(gaps, packetize(2, false, make_frame(500, 3))).size() == 1);
    CHECK(feed(gaps, packetize_at(5, 3, make_frame(500, 4))).size() == 1); // 越过 3、4
    CHECK(gaps.frames_lost() == 2);
    CHECK(feed(gaps, packetize_at(6, 2, make_frame(500, 5))).empty());     // 依赖第 4 帧
    CHECK(gaps.frames_lost() == 3 && gaps.needs_refresh());
    CHECK(feed(gaps, packetize_at(7, 2, make_frame(500, 6))).size() == 1); // 依赖第 5 帧
    CHECK(feed(gaps, packetize_at(8, 7, make_frame(500, 7))).size() == 1); // 依赖第 1 帧
    CHECK(gaps.frames_lost() == 3 && gaps.frames_delivered() == 6);
}

struct TestBitWriter {
    std::vector<uint8_t> bytes;
    int bit_count = 0;

    void write_bit(uint32_t b)
    {
        if ((bit_count & 7) == 0) {
            bytes.push_back(0);
        }
        if (b != 0) {
            bytes.back() |= static_cast<uint8_t>(1u << (7 - (bit_count & 7)));
        }
        ++bit_count;
    }

    void write_bits(uint32_t count, uint32_t val)
    {
        for (int i = static_cast<int>(count) - 1; i >= 0; --i) {
            write_bit((val >> i) & 1u);
        }
    }

    void write_ue(uint32_t val)
    {
        const uint32_t code = val + 1u;
        uint32_t bits = 0;
        for (uint32_t t = code; t > 0; t >>= 1) {
            ++bits;
        }
        for (uint32_t i = 0; i + 1u < bits; ++i) {
            write_bit(0);
        }
        write_bits(bits, code);
    }
};

std::vector<uint8_t> make_annexb_nal(uint8_t hdr0, bool two_byte_hdr, uint8_t hdr1, const std::vector<uint8_t> &rbsp)
{
    std::vector<uint8_t> out = {0x00, 0x00, 0x00, 0x01, hdr0};
    if (two_byte_hdr) {
        out.push_back(hdr1);
    }
    int zeros = 0;
    for (uint8_t b : rbsp) {
        if (zeros >= 2 && b <= 0x03) {
            out.push_back(0x03);
            zeros = 0;
        }
        out.push_back(b);
        zeros = (b == 0) ? (zeros + 1) : 0;
    }
    return out;
}

void test_bitstream_dimensions()
{
    auto make_h264 = [](uint32_t w, uint32_t h) {
        const uint32_t mbs_w = (w + 15u) / 16u;
        const uint32_t mbs_h = (h + 15u) / 16u;
        const uint32_t pad_w = mbs_w * 16u - w;
        const uint32_t pad_h = mbs_h * 16u - h;
        TestBitWriter bw;
        bw.write_bits(8, 100); // High profile
        bw.write_bits(8, 0);
        bw.write_bits(8, 41);
        bw.write_ue(0); // sps_id
        bw.write_ue(1); // chroma_format_idc = 4:2:0
        bw.write_ue(0); // bit_depth_luma_minus8
        bw.write_ue(0); // bit_depth_chroma_minus8
        bw.write_bit(0); // qpprime_y_zero_transform_bypass_flag
        bw.write_bit(0); // seq_scaling_matrix_present_flag
        bw.write_ue(0); // log2_max_frame_num_minus4
        bw.write_ue(0); // pic_order_cnt_type
        bw.write_ue(0); // log2_max_pic_order_cnt_lsb_minus4
        bw.write_ue(2); // max_num_ref_frames
        bw.write_bit(0); // gaps
        bw.write_ue(mbs_w - 1u);
        bw.write_ue(mbs_h - 1u);
        bw.write_bit(1); // frame_mbs_only_flag
        bw.write_bit(1); // direct_8x8
        if (pad_w > 0 || pad_h > 0) {
            bw.write_bit(1);
            bw.write_ue(0);
            bw.write_ue(pad_w / 2u);
            bw.write_ue(0);
            bw.write_ue(pad_h / 2u);
        } else {
            bw.write_bit(0);
        }
        return make_annexb_nal(0x67, false, 0, bw.bytes);
    };

    auto make_hevc = [](uint32_t w, uint32_t h) {
        const uint32_t coded_w = ((w + 15u) / 16u) * 16u;
        const uint32_t coded_h = ((h + 15u) / 16u) * 16u;
        const uint32_t pad_w = coded_w - w;
        const uint32_t pad_h = coded_h - h;
        TestBitWriter bw;
        bw.write_bits(4, 0); // vps_id
        bw.write_bits(3, 0); // max_sub_layers_minus1
        bw.write_bit(1);     // temporal_nesting
        for (int i = 0; i < 12; ++i) {
            bw.write_bits(8, 0); // profile_tier_level(1, 0)
        }
        bw.write_ue(0); // sps_id
        bw.write_ue(1); // chroma_format_idc = 4:2:0
        bw.write_ue(coded_w);
        bw.write_ue(coded_h);
        if (pad_w > 0 || pad_h > 0) {
            bw.write_bit(1);
            bw.write_ue(0);
            bw.write_ue(pad_w / 2u);
            bw.write_ue(0);
            bw.write_ue(pad_h / 2u);
        } else {
            bw.write_bit(0);
        }
        return make_annexb_nal(0x42, true, 0x01, bw.bytes); // nal_type 33
    };

    auto make_av1 = [](uint32_t w, uint32_t h) {
        TestBitWriter bw;
        bw.write_bits(3, 0); // seq_profile
        bw.write_bit(0);     // still_picture
        bw.write_bit(0);     // reduced_still
        bw.write_bit(0);     // timing_info_present
        bw.write_bit(0);     // initial_display_delay_present
        bw.write_bits(5, 0); // operating_points_cnt_minus_1
        bw.write_bits(12, 0); // operating_point_idc
        bw.write_bits(5, 8);  // seq_level_idx (> 7 -> tier bit)
        bw.write_bit(0);      // seq_tier
        bw.write_bits(4, 15); // frame_width_bits_minus_1 (16 bits)
        bw.write_bits(4, 15); // frame_height_bits_minus_1 (16 bits)
        bw.write_bits(16, w - 1u);
        bw.write_bits(16, h - 1u);
        std::vector<uint8_t> obu;
        obu.push_back(0x0Au); // OBU_SEQUENCE_HEADER (1 << 3) | obu_has_size_field (0x02)
        obu.push_back(static_cast<uint8_t>(bw.bytes.size()));
        obu.insert(obu.end(), bw.bytes.begin(), bw.bytes.end());
        return obu;
    };

    uint32_t w = 0;
    uint32_t h = 0;
    const auto h264_1600 = make_h264(1600, 900);
    CHECK(pf::parse_bitstream_dimensions(PF_CODEC_H264, h264_1600.data(), h264_1600.size(), w, h));
    CHECK(w == 1600 && h == 900);

    const auto h264_1080 = make_h264(1920, 1080);
    CHECK(pf::parse_bitstream_dimensions(PF_CODEC_H264, h264_1080.data(), h264_1080.size(), w, h));
    CHECK(w == 1920 && h == 1080);

    const auto hevc_1600 = make_hevc(1600, 900);
    CHECK(pf::parse_bitstream_dimensions(PF_CODEC_HEVC, hevc_1600.data(), hevc_1600.size(), w, h));
    CHECK(w == 1600 && h == 900);

    const auto hevc_1080 = make_hevc(1920, 1080);
    CHECK(pf::parse_bitstream_dimensions(PF_CODEC_HEVC, hevc_1080.data(), hevc_1080.size(), w, h));
    CHECK(w == 1920 && h == 1080);

    const auto av1_1600 = make_av1(1600, 900);
    CHECK(pf::parse_bitstream_dimensions(PF_CODEC_AV1, av1_1600.data(), av1_1600.size(), w, h));
    CHECK(w == 1600 && h == 900);

    const auto av1_1080 = make_av1(1920, 1080);
    CHECK(pf::parse_bitstream_dimensions(PF_CODEC_AV1, av1_1080.data(), av1_1080.size(), w, h));
    CHECK(w == 1920 && h == 1080);
}

} // namespace

int main()
{
    test_bitstream_dimensions();
    test_sizes();
    test_reorder_and_duplicates();
    test_first_frame_must_be_keyframe();
    test_loss_then_recovery();
    test_interleaved_frames();
    test_index_wraparound();
    test_garbage();
    test_frame_meta();
    test_reports();
    test_clock_sync();
    test_net_sim_config();
    test_retransmission();
    test_tail_loss();
    test_whole_frame_missing();
    test_wait_gives_up();
    test_keyframe_does_not_wait();
    test_incomplete_keyframe_is_kept();
    test_reordering_is_not_nacked();
    test_nack_packet();
    test_fec_math();
    test_fec_recovery();
    test_loss_meter();
    test_recovery_frame();
    test_whole_frame_overdue();
    test_broken_chain();
    test_require_keyframe();
    test_frames_behind_incomplete_keyframe();
    test_reference_history();
    if (failures != 0) {
        std::printf("%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("media packet test passed\n");
    return 0;
}
