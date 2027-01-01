/*
 * playfast core 的公共接口。
 *
 * 这是一个纯 C 头文件：桌面端的 Qt 外壳、SDL3 会话进程，以及以后移动端的
 * Swift / Kotlin / Dart 绑定，都只通过这里和 core 打交道。
 *
 * 约定：
 *   - 所有字符串都是 UTF-8。
 *   - 返回 pf_result 的函数：PF_OK 表示成功，负数表示失败，正数是"没出错但也没有结果"的状态。
 *   - 同一个 pf_session 不是线程安全的，调用方要自己保证串行访问。
 *
 * 两个角色：
 *   - 被控端 pf_host：采集一块屏幕 -> 硬件编码 -> 用 UDP 发给控制端。
 *   - 控制端 pf_session：收 -> 硬件解码，把解出来的显存纹理交给调用方上屏。
 * 两者可以在两台机器上，也可以在同一个进程里（pf_session_config.loopback，测试和量延迟用）。
 *
 * 现状（里程碑 M4）：
 *   - 控制面走 QUIC（ngtcp2 + OpenSSL 3.6 TLS 1.3），与自研 UDP 媒体面按 RFC 9443 共用一个 UDP 端口。
 *   - 身份与认证：被控端持久保存设备 ID（当前 9 位纯数字、协议预留 9..32 位以备扩充）、8 位数字/英文校验码
 *     和自签 ECDSA P-256 证书；连接时在 QUIC 控制流上用绑定 TLS exporter 的 SPAKE2 双向认证并协商硬件编解码能力
 *     （默认优先级 AV1 > HEVC > H.264，支持可选 4:4:4 无色度抽样硬件管线）。
 *   - 媒体面双向认证加密：使用控制面 TLS 会话导出的方向密钥，全部视频/控制/输入/音频数据报均经 AES-256-GCM 封装与
 *     2048 包滑动窗口防重放。
 *   - 输入通道：键鼠输入走加密 UDP 媒体面，每个输入包捎带最近尚未确认的事件，丢包免等待重传，接收端保序去重交付；
 *     被控端支持 Windows SendInput 系统级输入注入，断开时自动释放按键防粘键。
 *   - 音频通道：被控端通过 Windows WASAPI Loopback 采集默认系统音频，经 Opus（48 kHz 立体声 10 ms 低延迟模式）
 *     编码并带 1 帧可选冗余发往控制端；控制端解码缓冲并提供线程安全的 pf_session_read_audio 拉取接口。
 *   - 丢包靠冗余包（FEC）、重传和参考帧失效来救，都救不回来才发关键帧。
 *   - 被控端同一时间只服务一个控制端；后续控制端会经控制面明确返回忙碌拒绝。
 *   - 目前只有 Windows 实现（DXGI + Intel VPL / NVIDIA NVENC / AMD AMF 硬编 + AMD AMF / D3D11VA / NVDEC / VPL 硬解），
 *     其他平台返回 PF_ERR_UNSUPPORTED。
 */
#ifndef PLAYFAST_CORE_H
#define PLAYFAST_CORE_H

#include <stddef.h>
#include <stdint.h>

#if defined(PF_CORE_SHARED)
#  if defined(_WIN32)
#    if defined(PF_CORE_BUILDING)
#      define PF_API __declspec(dllexport)
#    else
#      define PF_API __declspec(dllimport)
#    endif
#  else
#    define PF_API __attribute__((visibility("default")))
#  endif
#else
#  define PF_API
#endif

#ifdef __cplusplus
extern "C" {
#endif

typedef enum pf_result {
    PF_OK = 0,
    PF_NO_FRAME = 1, /* 等待时间内没有新画面。不是错误。 */
    PF_ERR_INVALID_ARGUMENT = -1,
    PF_ERR_OUT_OF_MEMORY = -2,
    PF_ERR_INTERNAL = -3,
    /* 这台机器（或这个平台）做不了：没有可用的硬件编码器 / 解码器。按产品基调，不会退回软件编解码。 */
    PF_ERR_UNSUPPORTED = -4,
    PF_ERR_NOT_FOUND = -5,
    /* 采集、编码、解码设备出错且恢复不了。详情见 pf_session_last_error。 */
    PF_ERR_DEVICE = -6,
    /* 连不上对端，或者连上之后对端不再回应。详情见 pf_session_last_error。 */
    PF_ERR_CONNECTION = -7,
    /* 控制面认证或接入被拒：校验码错误、设备 ID 或证书指纹不匹配、尝试次数过多。 */
    PF_ERR_AUTH = -8,
    /* 对方明确报告正在服务其他连接，不表示配对码失效。 */
    PF_ERR_BUSY = -9
} pf_result;

/* 没有指定端口时用的被控端 UDP 端口与公网信令/中继服务端默认端口。 */
#define PF_DEFAULT_PORT 36880
#ifndef PF_DEFAULT_SERVER_PORT
#  define PF_DEFAULT_SERVER_PORT 36881
#endif

typedef enum pf_connection_mode {
    PF_CONN_NONE = 0,   /* 尚未建立连接 */
    PF_CONN_DIRECT = 1, /* 局域网直连或公网 P2P 打洞直连 */
    PF_CONN_RELAY = 2   /* 经 4 字节裸 UDP 中继转发 */
} pf_connection_mode;

/* 音频流固定 PCM 格式：48 kHz 立体声 interleaved Float32，Opus 10 ms 帧（480 样本帧）。 */
#define PF_AUDIO_SAMPLE_RATE 48000u
#define PF_AUDIO_CHANNELS 2u
#define PF_AUDIO_FRAME_SAMPLES 480u
#define PF_AUDIO_DEFAULT_BITRATE_KBPS 128u

/* 被控端检测到本地物理键鼠输入后，默认屏蔽控制端键鼠输入的时长（毫秒）。 */
#define PF_DEFAULT_LOCAL_INPUT_HOLD_MS 5000u

/* 远端光标位图单边最大像素尺寸（RGBA32）。 */
#define PF_MAX_CURSOR_DIMENSION 256u

/* 双向文本剪贴板单次同步最大 UTF-8 字节数（256 KiB）。 */
#define PF_MAX_CLIPBOARD_BYTES 262144u

/* 单台被控端最多上报的显示器数量。 */
#define PF_MAX_DISPLAYS 32u

/* 单块显示器最多上报的可切换物理分辨率模式数量。 */
#define PF_MAX_DISPLAY_MODES 64u

/* 视频目标码率范围与默认值（kbps）。 */
#define PF_MIN_BITRATE_KBPS 2000u
#define PF_MAX_BITRATE_KBPS 100000u
#define PF_DEFAULT_BITRATE_KBPS 20000u

/* 远程锁屏解锁凭据最大 UTF-8 字节数（仅在内存中加密传输，被控端零落盘）。 */
#define PF_MAX_UNLOCK_SECRET_BYTES 128u

typedef enum pf_unlock_kind {
    PF_UNLOCK_PASSWORD = 0, /* Windows 系统密码（输入完毕自动补发 Enter） */
    PF_UNLOCK_PIN = 1       /* Windows Hello PIN 码（输入最后一位自动提交，不额外补 Enter） */
} pf_unlock_kind;

typedef enum pf_unlock_status {
    PF_UNLOCK_STATUS_NONE = 0,
    PF_UNLOCK_STATUS_OK = 1,
    PF_UNLOCK_STATUS_NOT_LOCKED = 2,
    PF_UNLOCK_STATUS_UNSUPPORTED = 3,
    PF_UNLOCK_STATUS_FAILED = 4,
    PF_UNLOCK_STATUS_BUSY = 5
} pf_unlock_status;

typedef enum pf_codec {
    PF_CODEC_H264 = 1,
    PF_CODEC_HEVC = 2,
    PF_CODEC_AV1 = 3
} pf_codec;

/* 硬件编解码格式位掩码（与控制面能力位一致，严格仅包含硬件编解码能力）。 */
#define PF_FORMAT_BIT_H264     (1u << 0)
#define PF_FORMAT_BIT_HEVC     (1u << 1)
#define PF_FORMAT_BIT_AV1      (1u << 2)
#define PF_FORMAT_BIT_H264_444 (1u << 3)
#define PF_FORMAT_BIT_HEVC_444 (1u << 4)
#define PF_FORMAT_BIT_AV1_444  (1u << 5)

typedef enum pf_chroma {
    /* 默认（零初始化）：YUV 4:2:0，兼容所有硬件编解码器，码率更省。 */
    PF_CHROMA_420 = 0,
    /*
     * 优先协商硬件 YUV 4:4:4（面向办公锐利彩字 / 代码 / CAD 场景）：
     * 两端硬件均支持时使用 4:4:4，任一端显卡不支持硬件 4:4:4 时自动回退到硬件 4:2:0（绝不退回软编软解）。
     */
    PF_CHROMA_444 = 1,
    /* 强制要求硬件 YUV 4:4:4：任一端显卡不支持硬件 4:4:4 时直接返回 PF_ERR_UNSUPPORTED。 */
    PF_CHROMA_444_STRICT = 2
} pf_chroma;

typedef enum pf_frame_format {
    /*
     * texture 是 ID3D11Texture2D*，像素格式 NV12（BT.709，limited range，色度左对齐），
     * 建在 pf_session_config.d3d11_device 上，带 D3D11_BIND_SHADER_RESOURCE。
     * 它可能是一个纹理数组，这一帧在第 array_index 个切片里。
     * 纹理本身可能比画面大（编码器按 16 对齐），有效区域是左上角的 width x height。
     */
    PF_FRAME_FORMAT_D3D11_NV12 = 1,
    /*
     * texture 是 ID3D11Texture2D*，像素格式 DXGI_FORMAT_R8_UNORM 纹理数组（BT.709，limited range，YUV 4:4:4 平面），
     * 建在 pf_session_config.d3d11_device 上，带 D3D11_BIND_SHADER_RESOURCE：
     *   切片 array_index + 0 = Y 平面，array_index + 1 = U (Cb) 平面，array_index + 2 = V (Cr) 平面。
     */
    PF_FRAME_FORMAT_D3D11_YUV444 = 2,
    /*
     * texture 是 ID3D11Texture2D*，像素格式 DXGI_FORMAT_AYUV（BT.709，limited range，YUV 4:4:4 打包），
     * 建在 pf_session_config.d3d11_device 上，带 D3D11_BIND_SHADER_RESOURCE，这一帧在第 array_index 个切片里。
     * 在 D3D11 中以 DXGI_FORMAT_R8G8B8A8_UNORM 建 SRV 时，.x = V (Cr)，.y = U (Cb)，.z = Y，.w = A。
     */
    PF_FRAME_FORMAT_D3D11_AYUV = 3,
    /*
     * Android 硬件解码（AMediaCodec）已将画面零拷贝提交至绑定的 ANativeWindow*（SurfaceView），
     * 此时 pf_frame.texture 为 NULL，width / height / index / timing 正常填充。
     */
    PF_FRAME_FORMAT_ANDROID_SURFACE = 4
} pf_frame_format;

typedef enum pf_log_level {
    PF_LOG_INFO = 1,
    PF_LOG_WARNING = 2,
    PF_LOG_ERROR = 3
} pf_log_level;

typedef enum pf_input_event_type {
    PF_INPUT_POINTER_MOTION = 1,   /* 绝对指针移动：x / y 为远程画面像素坐标 */
    PF_INPUT_POINTER_BUTTON = 2,   /* 鼠标按键：code 为 pf_mouse_button，pressed 非 0 表示按下 */
    PF_INPUT_POINTER_WHEEL = 3,    /* 鼠标滚轮：x 为水平增量 dx，y 为垂直增量 dy（向上/向右为正） */
    PF_INPUT_KEY = 4,              /* 键盘物理键：code 为 USB HID Usage Page 0x07 扫描码（同 SDL_Scancode），pressed 非 0 表示按下 */
    PF_INPUT_POINTER_RELATIVE = 5  /* 相对指针位移：x 为水平增量 dx，y 为垂直增量 dy（用于 3D/FPS 游戏无边界视角） */
} pf_input_event_type;

typedef enum pf_mouse_button {
    PF_MOUSE_BUTTON_LEFT = 1,
    PF_MOUSE_BUTTON_MIDDLE = 2,
    PF_MOUSE_BUTTON_RIGHT = 3,
    PF_MOUSE_BUTTON_X1 = 4,
    PF_MOUSE_BUTTON_X2 = 5
} pf_mouse_button;

typedef enum pf_input_block_reason {
    PF_INPUT_BLOCK_NONE = 0,
    PF_INPUT_BLOCK_LOCAL_USER = 1,          /* 被控端本机物理键鼠正在操作（默认 5 秒本地优先） */
    PF_INPUT_BLOCK_VIEW_ONLY = 2,           /* 被控端处于仅观看模式（未允许键鼠注入） */
    PF_INPUT_BLOCK_ELEVATED = 3,            /* 被控端前台为管理员窗口或安全桌面，普通用户态进程受 Windows UIPI 限制无法注入（需启用系统服务） */
    PF_INPUT_BLOCK_DESKTOP_INACCESSIBLE = 4 /* 被控端处于锁屏、屏保或 UAC 安全桌面，普通用户态进程无法采集画面（需启用系统服务） */
} pf_input_block_reason;

/*
 * 远端光标最新形状与可见性快照（经 QUIC 控制流可靠同步，由控制端本地硬件光标绘制）。
 *   - serial：自会话创建起单调递增的变更序号（0 表示尚未收到任何光标更新）。
 *   - visible：非 0 表示显示，0 表示隐藏。
 *   - has_shape：非 0 表示 width/height/hotspot 与 RGBA32 像素数据有效。
 *   - relative_mode：非 0 表示远端应用/游戏主动隐藏或锁定了系统光标（如 FPS 视角控制），
 *     控制端应隐藏本地光标并切换为相对鼠标捕获模式（发送 pf_session_send_pointer_relative）。
 */
typedef struct pf_cursor_shape {
    uint64_t serial;
    uint64_t shape_hash;
    uint32_t visible;
    uint32_t has_shape;
    uint32_t width;
    uint32_t height;
    uint32_t hotspot_x;
    uint32_t hotspot_y;
    uint32_t relative_mode;
} pf_cursor_shape;

/* pf_input_event.flags 的位标志（目前用于 PF_INPUT_KEY）。 */
#define PF_KEY_FLAG_REPEAT 1u

/*
 * 经输入通道传输的一条键鼠事件。
 * 同一会话内 sequence 从 1 开始单调递增，被控端按序去重交付。
 */
typedef struct pf_input_event {
    pf_input_event_type type;
    uint32_t sequence;
    float x;
    float y;
    uint32_t code;
    uint32_t pressed;
    uint32_t flags;
} pf_input_event;

/* 被控端收到有序去重后的控制端输入事件时在控制线程调用。event 只在回调期间有效。 */
typedef void (*pf_input_callback)(const pf_input_event *event, void *user);

/* 可能从 core 的内部线程调用。message 只在回调期间有效。 */
typedef void (*pf_log_callback)(pf_log_level level, const char *message, void *user);

/* 一块可以采集的显示输出。 */
typedef struct pf_output_info {
    char name[64];     /* 例如 "\\.\DISPLAY1" */
    char adapter[128]; /* 驱动它的显卡 */
    int32_t x;         /* 在虚拟桌面里的位置，像素 */
    int32_t y;
    uint32_t width;
    uint32_t height;
    void *native_monitor; /* Windows 上是 HMONITOR */
} pf_output_info;

/* 被控端通过控制流下发的一块可切换显示器信息。 */
typedef struct pf_display_info {
    uint32_t index;
    int32_t x;
    int32_t y;
    uint32_t width;
    uint32_t height;
    uint32_t primary; /* 非 0 表示主显示器 */
    char name[64];
} pf_display_info;

/* 被控端当前活动显示器支持的一档物理分辨率模式。 */
typedef struct pf_display_mode {
    uint32_t width;
    uint32_t height;
    uint32_t refresh_hz;
} pf_display_mode;

/*
 * 本机被控端持久身份：
 *   - device_id：9..32 位纯数字字符串（当前默认 9 位，尽量按本机硬件/系统信息确定性派生，
 *     预留扩充位数与信令服务器唯一性校验后重分配）。
 *   - access_code：8 位数字/英文校验码（首次随机生成，支持手动自定义修改）。
 *   - cert_fingerprint：本机长期自签 ECDSA P-256 证书的 SHA-256 指纹（64 位小写十六进制）。
 * 未手动修改前持久化保存、一直保持不变。
 */
typedef struct pf_host_identity {
    char device_id[33];
    char access_code[16];
    char cert_fingerprint[65];
} pf_host_identity;

/* 一个到远程主机的会话。不透明类型。 */
typedef struct pf_session pf_session;

typedef struct pf_session_config {
    /*
     * 必填。被控端的地址："主机" 或 "主机:端口"，主机是 IPv4 地址或能解析出 IPv4 地址的名字；
     * 没写端口时用 PF_DEFAULT_PORT。loopback 非 0 时它只用来显示。
     */
    const char *host;

    /*
     * 必填。ID3D11Device*，调用方用来上屏的那个设备；解码也在它上面做，
     * 所以解出来的纹理可以直接采样，不用拷贝。
     * 创建时要带 D3D11_CREATE_DEVICE_VIDEO_SUPPORT。core 会 AddRef，并打开它的 multithread protection。
     */
    void *d3d11_device;

    /*
     * 非 0：本机回环。在这个进程里起一个只听 127.0.0.1 的临时被控端，再连上它；
     * 控制面（QUIC + SPAKE2）和媒体面照样走一遍 UDP，和连远端时是同一套代码。
     * loopback 非 0 时由 core 自动内部配对校验码，不读写磁盘上的持久身份。
     */
    uint32_t loopback;
    uint32_t capture_output; /* loopback 非 0 时采集第几块输出，编号同 pf_get_capture_output。 */
    pf_codec codec;          /* 0 表示自动按两端硬件能力协商（默认优先级 AV1 > HEVC > H.264）；非 0 表示强制指定。 */
    uint32_t bitrate_kbps;   /* 0 表示使用被控端默认码率（20000）。 */

    /*
     * 认证信息（loopback 非 0 时忽略）：
     *   - device_id：可选。非空时（6..32 位纯数字）校验对端被控端的设备 ID 必须一致。
     *   - access_code：远端连接必填。8 位数字/英文校验码，经 TLS 通道绑定的 SPAKE2 验证（明文不上网）。
     *   - cert_fingerprint：可选。非空时（64 位十六进制）校验对端 TLS 证书 SHA-256 指纹必须一致。
     */
    const char *device_id;
    const char *access_code;
    const char *cert_fingerprint;

    /*
     * 仅 loopback 非 0 时生效：非 0 表示本机回环的内置临时被控端也开启系统音频采集；
     * 默认 0 避免本机回环把刚播出来的声音再次回采造成啸叫。远端连接忽略此项。
     */
    uint32_t enable_audio;

    /*
     * 非 0 时禁用控制端与被控端之间的双向文本剪贴板同步；
     * 默认 0（远端连接自动开启双向 UTF-8 文本同步，内置防回声抑制；loopback 模式不会挂载系统剪贴板监听）。
     */
    uint32_t disable_clipboard;

    /* 色度抽样偏好：默认 PF_CHROMA_420（0）；可选 PF_CHROMA_444（优先硬件 4:4:4，不支持回退硬件 4:2:0）或 PF_CHROMA_444_STRICT。 */
    pf_chroma chroma;

    /*
     * M5 公网信令与 4 字节裸 UDP 中继配置（可选，NULL 表示局域网/公网 IP 直连模式）：
     *   - server_address："主机" 或 "主机:端口"（默认 PF_DEFAULT_SERVER_PORT），也支持 "<server_key>@<主机[:端口]>" 快捷格式；
     *   - server_key：服务器私有接入密钥（如 pfk_...）；若已在 server_address 中带 "@"，此处可为 NULL；
     *   - force_relay：非 0 时跳过 P2P 打洞，强制经 4 字节裸 UDP 中继连接（调试/压测或受限网络用）；
     *   - disable_abr：非 0 时告知被控端关闭动态码率自适应（仅用于基准测试对比）。
     * 当配置了 server_address 时，config.host 可以传 6..32 位设备 ID（或置 NULL 并填写 config.device_id）。
     */
    const char *server_address;
    const char *server_key;
    uint32_t force_relay;
    uint32_t disable_abr;

    /*
     * 控制端显示画面区域的物理像素宽高（可选）：
     *   - 两者均非 0 时，被控端按该显示区域与被采集屏幕物理分辨率等比计算编码分辨率，且最大不超过被控端物理分辨率，
     *     在不损失实际显示清晰度的前提下节省编码开销与传输带宽；
     *   - 任一为 0（默认零初始化）表示不限制，按被控端物理分辨率原样编码。
     * 会话运行期间显示区域大小改变时，可通过 pf_session_set_view_size 动态更新。
     */
    uint32_t view_width;
    uint32_t view_height;

    /*
     * 非 0 时禁用控制端音频解码与抖动缓冲（例如 --no-audio 或无音频 loopback），避免预建 OpusDecoder。
     * 默认 0 表示按需启用音频接收。
     */
    uint32_t disable_audio;

    /*
     * 可选。原生渲染窗口句柄（Android 传入 ANativeWindow*，可为 NULL 并在运行期通过 pf_session_set_native_window 绑定）。
     * Windows 桌面端保持 NULL，继续使用 d3d11_device。
     */
    void *native_window;
} pf_session_config;

/*
 * 一帧走过各个环节的时刻，微秒，时基同 pf_clock_now_us（控制端这台机器的时钟）。
 *
 * 前四项发生在被控端，是用估计出来的时钟差换算到本机时钟的。时钟差靠来回对时估计，
 * 误差最多是往返时间的一半（局域网里通常远小于 1 ms，回环时几十微秒）；
 * 所以"编码完 -> 收到"这一段可能偏大或偏小这么多，甚至略小于 0。同一端的几项之间的差是准的。
 * 还没对上时（刚连上的头几帧可能遇到），前四项按"编码完 = 收到"倒推。
 */
typedef struct pf_frame_timing {
    int64_t source_present_us; /* 系统把这一帧桌面合成出来 */
    int64_t captured_us;       /* 采集拿到它 */
    int64_t converted_us;      /* 颜色转换的命令提交完（GPU 上是异步的，实际耗时会算进编码里） */
    int64_t encoded_us;        /* 编码器吐出码流 */
    int64_t received_us;       /* 控制端收齐这一帧的最后一个包 */
    int64_t decoded_us;        /* 解码调用返回（GPU 上的解码是异步的，实际完成会更晚一点） */
} pf_frame_timing;

typedef struct pf_frame {
    pf_frame_format format;
    /* 归 session 所有；下一次返回 PF_OK 的 pf_session_acquire_frame 或 pf_session_destroy 之后失效。 */
    void *texture;
    uint32_t array_index;
    uint32_t width;
    uint32_t height;
    uint64_t index;         /* 采集端的帧序号，从 0 开始。不连续说明中间有帧被丢掉了。 */
    uint32_t encoded_bytes; /* 这一帧的码流大小 */
    uint32_t keyframe;      /* 非 0 表示关键帧 */
    pf_frame_timing timing;
} pf_frame;

PF_API const char *pf_version_string(void);
PF_API const char *pf_result_string(pf_result result);

/* 单调时钟，微秒。 */
PF_API int64_t pf_clock_now_us(void);

/* 一个会话的传输统计。计数都是从会话创建起累计的。 */
typedef struct pf_session_stats {
    uint32_t connected;         /* 非 0：收到过被控端的回应 */
    int64_t rtt_us;             /* 最近一次量到的往返时间，微秒；还没量到是 -1 */
    uint64_t frames_received;   /* 收齐并交去解码的帧 */
    uint64_t frames_lost;       /* 没收齐的帧、被后面的帧越过去的帧，和因为缺参考帧解不了的帧 */
    uint64_t datagrams_invalid; /* 格式不对、或者不是被控端发来的数据报 */
    uint64_t queue_overflows;   /* 解码跟不上、把积压的帧整批丢掉的次数 */
    uint64_t keyframe_requests; /* 向被控端要关键帧的次数 */
    uint64_t retransmit_requests; /* 向被控端要重传的次数（一次可以要一帧里的好几个包） */
    uint64_t packets_recovered; /* 丢了、靠冗余包（FEC）算回来的数据报 */
    uint32_t loss_permille;     /* 最近量到的丢包率，千分之几（最近 5 秒里最高的一秒） */
    /*
     * 丢了帧之后，向被控端要"恢复帧"的次数：一个不依赖丢掉的那几帧的普通帧（参考帧失效），
     * 比关键帧小得多。被控端做不到时会改发关键帧。不算在 keyframe_requests 里。
     */
    uint64_t recovery_requests;
    pf_codec negotiated_codec;    /* 控制面协商出的视频 codec；认证完成前为 0 */
    char peer_device_id[33];      /* 已认证被控端的设备 ID */
    char peer_cert_fingerprint[65]; /* 已认证被控端的 TLS 证书 SHA-256 指纹 */
    char peer_host_name[128];     /* 已认证被控端的主机名（UTF-8，可空） */
    char peer_platform[16];       /* 已认证被控端的系统平台（windows / macos / android / ios，可空） */
    uint64_t input_events_sent;      /* 通过输入通道发送的键鼠事件数 */
    uint64_t input_events_acked;     /* 已被被控端确认收到的键鼠事件数 */
    uint64_t input_packets_sent;     /* 发出的加密输入数据报数（含未确认重发） */
    uint64_t audio_packets_received; /* 收到的合法加密音频数据报数 */
    uint64_t audio_frames_decoded;   /* 成功解码的 10 ms Opus 音频帧数 */
    uint64_t audio_frames_plc;       /* 丢包期间由 Opus PLC 补帧的次数 */
    uint64_t audio_frames_recovered; /* 由 1 帧冗余无损救回的音频帧数 */
    uint64_t cursor_updates_received;         /* 经控制流收到的远端光标更新次数 */
    uint32_t remote_input_blocked;            /* 非 0：被控端当前暂停接受远端键鼠输入 */
    uint32_t remote_input_block_reason;       /* pf_input_block_reason */
    uint32_t remote_input_block_remaining_ms; /* 本地键鼠优先剩余倒计时（毫秒），到期后自动恢复为 0 */
    uint64_t clipboard_sent;                  /* 发往被控端的剪贴板文本次数 */
    uint64_t clipboard_received;              /* 收到并同步到本机的被控端剪贴板文本次数 */
    uint32_t active_display_index;            /* 被控端当前正在采集的显示器编号 */
    uint32_t display_count;                   /* 被控端上报的可用显示器数量 */
    uint32_t negotiated_chroma_444;           /* 非 0：控制面协商为硬件 YUV 4:4:4 模式；0 为 4:2:0 */
    pf_connection_mode connection_mode;       /* 当前数据通路类型：直连（LAN/P2P）或 4 字节 UDP 中继 */
    uint32_t target_bitrate_kbps;             /* 当前生效目标码率 / 中继上限（kbps） */
    uint32_t nack_disabled;                   /* 非 0：中继或高延迟路径下已关闭视频分包 NACK 重传 */
    uint32_t common_format_mask;              /* 控制端与被控端共同支持的硬件编解码格式位掩码（PF_FORMAT_BIT_*） */
    uint32_t rx_bitrate_kbps;                 /* 控制端最近 500 ms 实测视频+FEC 接收码率（kbps） */
    uint32_t abr_disabled;                    /* 非 0：当前会话已切换为固定码率（关闭 ABR） */
    uint32_t display_modes_serial;            /* 被控端下发当前显示器可用物理分辨率列表时的递增版本号 */
    uint32_t remote_locked;                   /* 非 0：被控端当前处于 Windows 锁屏态（WTS_SESSIONSTATE_LOCK） */
    uint32_t remote_can_unlock;               /* 非 0：被控端具备 SYSTEM 服务锁屏解锁能力 */
    uint32_t unlock_result_serial;            /* 最近一次远程解锁结果递增序号 */
    uint32_t unlock_result_status;            /* pf_unlock_status */
    uint32_t privacy_screen_supported;        /* 非 0：被控端支持零采集污染的纯黑物理隐私屏（Win10 2004+） */
    uint32_t privacy_screen_enabled;          /* 非 0：被控端物理显示器当前处于 100% 纯黑隐私屏开启状态 */
    uint32_t transfer_active;                 /* 非 0：当前正在经 QUIC 独立单向流向远端传输拖拽文件 */
    uint32_t transfer_progress_permille;      /* 当前批次拖拽文件发送进度（0..1000） */
    uint32_t transfer_files_done;             /* 当前批次已完成发送的文件/目录条目数 */
    uint32_t transfer_files_total;            /* 当前批次总文件/目录条目数 */
    uint32_t transfer_completed_serial;       /* 最近一次拖拽文件批次全部传输完成的递增序号 */
} pf_session_stats;

/* 被控端：采集这台机器的一块屏幕，编码后发给连上来的控制端。不透明类型。 */
typedef struct pf_host pf_host;

typedef struct pf_host_config {
    /*
     * 在哪个本机地址上听。NULL 表示 "127.0.0.1"：只有本机上的控制端连得上。
     * 要让别的机器连，填这台机器在那个网络里的 IPv4 地址，或者 "0.0.0.0"（所有网卡）。
     */
    const char *bind_address;
    uint16_t port; /* 0 表示 PF_DEFAULT_PORT。 */
    /* 可选。只接受从这个 IPv4 地址来的控制端；NULL 表示不限制。 */
    const char *allow_address;
    uint32_t capture_output; /* 采集第几块输出，编号同 pf_get_capture_output。 */
    pf_codec codec;          /* 0 表示按本机全部可用硬编与对端自动协商（AV1 > HEVC > H.264）；非 0 表示固定只用该 codec。 */
    uint32_t bitrate_kbps;   /* 0 表示默认（20000）。 */

    /*
     * 持久身份与凭证配置：
     *   - data_dir：持久身份目录；NULL 表示本机默认目录（Windows: %LOCALAPPDATA%\playfast）。
     *   - device_id：可选覆盖（6..32 位纯数字）；NULL 表示使用持久保存的值（首次按机器信息派生并写入）。
     *   - access_code：可选覆盖（8 位数字/英文）；NULL 表示使用持久保存的值（首次随机生成并写入）。
     */
    const char *data_dir;
    const char *device_id;
    const char *access_code;

    /*
     * 可选。收到控制端有序去重后的输入事件时在控制线程回调；传 NULL 表示只统计不回调。
     */
    pf_input_callback on_input;
    void *on_input_user;

    /*
     * 非 0 时，被控端在收到控制端有序去重后的键鼠事件时自动向本机操作系统注入输入
     * （Windows 上通过 SendInput 注入，控制端断开或超时自动释放所有未松开按键防粘键）。
     * 为 0 时仅触发统计与 on_input 回调，不触碰本机鼠标键盘（适合只观看模式和自动化测试）。
     */
    uint32_t inject_input;

    /*
     * 非 0 时，被控端在有控制端连接期间采集本机默认渲染设备音频（Windows WASAPI Loopback），
     * 经 Opus 48 kHz 立体声 10 ms 低延迟编码后加密发送给控制端；无音频设备时自动静默降级不影响视频。
     * 默认 0（保持纯视频与自动化测试隔离）。
     */
    uint32_t enable_audio;
    uint32_t audio_bitrate_kbps; /* 0 表示默认 PF_AUDIO_DEFAULT_BITRATE_KBPS（128 kbps），范围 24..320。 */

    /*
     * 被控端本地键鼠防争抢配置（仅 inject_input 非 0 时生效）：
     *   - local_input_hold_ms：检测到被控端本机物理键鼠输入后，取消/屏蔽控制端键鼠输入的持续毫秒数；
     *     0 表示使用默认值 PF_DEFAULT_LOCAL_INPUT_HOLD_MS（5000 ms）。本地持续操作会自动续期。
     *   - disable_local_input_hold：非 0 表示关闭本地输入抢占（允许远端与本机同时操作）。
     */
    uint32_t local_input_hold_ms;
    uint32_t disable_local_input_hold;

    /*
     * 非 0 时禁用被控端与控制端之间的双向文本剪贴板同步；默认 0（开启，单次最大 PF_MAX_CLIPBOARD_BYTES）。
     */
    uint32_t disable_clipboard;

    /*
     * 非 0 时在桌面切换时自动让采集、输入注入和本地键鼠监测线程跟随当前输入桌面
     * （例如 Windows 锁屏界面、登录界面与 UAC 安全桌面），配合 SYSTEM 服务运行以突破 UIPI。
     */
    uint32_t follow_input_desktop;

    /* 色度抽样配置：默认 PF_CHROMA_420（0，开放本机硬件 4:4:4 供客户端按需协商）；PF_CHROMA_444 主动偏好；PF_CHROMA_444_STRICT 强制锁定硬件 4:4:4。 */
    pf_chroma chroma;

    /*
     * M5 公网信令驻留与动态码率自适应（ABR）配置：
     *   - server_address / server_key：可选，非空时复用同一 UDP 端口向 playfast-server 注册设备 ID、
     *     保持 15 秒轻量心跳并接受远端 P2P 打洞或 4 字节中继呼叫（同时继续兼容局域网直连）；
     *   - disable_abr：非 0 时关闭动态码率自适应（锁定初始码率）；默认 0 开启 ABR；
     *   - min_bitrate_kbps：ABR 最低码率保护下限（kbps，0 表示默认 1500 kbps）。
     */
    const char *server_address;
    const char *server_key;
    uint32_t disable_abr;
    uint32_t min_bitrate_kbps;
} pf_host_config;

typedef struct pf_host_status {
    uint16_t port;             /* 实际在听的端口 */
    uint32_t client_connected; /* 非 0：现在有已认证的控制端连着 */
    char client_address[64];   /* 它的 "地址:端口"；没有时是空串 */
    uint64_t frames_sent;      /* 以下都是从创建起累计的 */
    uint64_t bytes_sent;       /* 码流字节数，不含包头 */
    uint64_t keyframes_sent;
    uint64_t clients_accepted; /* 接受过几次控制端（同一个控制端断了重连算新的一次） */
    uint64_t packets_retransmitted; /* 应控制端的要求重发的数据报 */
    uint64_t fec_packets_sent;      /* 发出去的冗余包（FEC） */
    uint32_t fec_percent;           /* 现在给每帧加百分之几的冗余包；0 = 不加 */
    uint64_t recovery_frames_sent;  /* 恢复帧：越过控制端丢掉的帧、去参考更早的帧的普通帧（参考帧失效） */
    pf_codec negotiated_codec;      /* 当前连着的控制端协商出来的 codec；未连接时为 0 */
    char device_id[33];             /* 本机被控端设备 ID */
    char access_code[16];           /* 本机被控端校验码 */
    char cert_fingerprint[65];      /* 本机 TLS 证书 SHA-256 指纹 */
    uint64_t input_events_received;  /* 有序去重后交付给被控端的键鼠事件总数 */
    uint64_t input_packets_received; /* 收到的合法加密输入数据报数 */
    uint32_t audio_enabled;          /* 非 0：被控端已开启系统音频采集 */
    uint64_t audio_frames_sent;      /* 发出的 10 ms Opus 音频帧数 */
    uint64_t audio_bytes_sent;       /* 发出的加密前音频包净荷总字节数 */
    uint64_t cursor_updates_sent;      /* 经控制流发出的远端光标更新次数 */
    uint32_t local_input_blocked;      /* 非 0：当前正处于被控端本机键鼠优先屏蔽窗口内 */
    uint32_t local_input_remaining_ms; /* 当前本地键鼠优先剩余毫秒数（0 表示未屏蔽） */
    uint64_t local_input_preemptions;  /* 自创建起被本机键鼠抢占控制权的累计次数 */
    uint64_t input_events_suppressed;  /* 本地优先屏蔽期间拦截丢弃的远端键鼠事件数 */
    uint32_t clipboard_enabled;        /* 非 0：被控端已开启双向文本剪贴板同步 */
    uint64_t clipboard_sent;           /* 发往控制端的剪贴板文本次数 */
    uint64_t clipboard_received;       /* 收到并写入本机的控制端剪贴板文本次数 */
    uint32_t active_display_index;     /* 当前正在采集的显示器编号 */
    uint32_t display_count;            /* 本机当前可切换的显示器数量 */
    uint32_t negotiated_chroma_444;    /* 非 0：当前连接协商为硬件 YUV 4:4:4 模式；0 为 4:2:0 */
    uint32_t signaling_online;         /* 非 0：已成功向公网信令服务器注册并在线 */
    pf_connection_mode connection_mode;/* 当前活跃连接通路：直连（LAN/P2P）或 4 字节 UDP 中继 */
    uint32_t target_bitrate_kbps;      /* ABR 当前动态目标视频码率（kbps） */
    uint32_t capture_width;            /* 当前被采集显示器的物理分辨率宽（像素） */
    uint32_t capture_height;           /* 当前被采集显示器的物理分辨率高（像素） */
    uint32_t encode_width;             /* 当前实际生效的硬件编码分辨率宽（像素，最大不超过 capture_width） */
    uint32_t encode_height;            /* 当前实际生效的硬件编码分辨率高（像素，最大不超过 capture_height） */
    uint32_t privacy_screen_supported; /* 非 0：本机系统支持 WDA_EXCLUDEFROMCAPTURE 纯黑物理隐私屏 */
    uint32_t privacy_screen_enabled;   /* 非 0：当前物理隐私屏已开启 */
} pf_host_status;

/* 进程级。callback 传 NULL 表示恢复默认（写到 stderr）。 */
PF_API void pf_set_log_callback(pf_log_callback callback, void *user);

/*
 * 读取（首次调用时自动派生/生成并持久化保存）本机被控端身份（ID 码、校验码、TLS 证书指纹）。
 * data_dir 为 NULL 时使用本机默认目录（Windows: %LOCALAPPDATA%\playfast）。
 */
PF_API pf_result pf_get_host_identity(const char *data_dir, pf_host_identity *out_identity);

/*
 * 读取本机被控端的持久同账号免配对密钥（owner_secret，格式 "pfo_" + 28 位 Base62，共 32 字符，capacity 至少 33）。
 * 该密钥不会随 8 位访客配对码刷新而失效，仅在客户端本地使用同账号零知识派生密钥（AES-256-GCM）加密封装，绝不明文上云。
 */
PF_API pf_result pf_get_host_owner_secret(const char *data_dir, char *out_secret, size_t capacity);

/*
 * 使用本机持久 ECDSA P-256 私钥（host_key.pem）为同账号设备托管绑定生成持有证明签名与未压缩公钥十六进制（130 字符 + '\0'）。
 */
PF_API pf_result pf_build_host_enrollment_proof(const char *data_dir, const char *username, uint64_t timestamp_ms,
                                                char *out_pubkey_hex, size_t pubkey_cap,
                                                char *out_sig_hex, size_t sig_cap);

/*
 * 手动修改并持久化保存本机设备 ID 和/或校验码。
 * 传 NULL 表示保持该项不变；非 NULL 时必须符合格式（device_id 为 6..32 位纯数字且不全为 0，
 * access_code 为 8 位 ASCII 数字/英文字母），否则返回 PF_ERR_INVALID_ARGUMENT。
 */
PF_API pf_result pf_set_host_identity(const char *data_dir, const char *device_id, const char *access_code);

/* 枚举接在桌面上的显示输出。index 从 0 开始，越界返回 PF_ERR_NOT_FOUND。 */
PF_API pf_result pf_get_capture_output(uint32_t index, pf_output_info *out_info);

/*
 * 检测给定的 D3D11 设备（ID3D11Device*）是否支持指定编码格式与色度模式的纯硬件解码（绝不含软件解码）：
 *   - codec 传 0 表示任意一种受支持格式（AV1 / HEVC / H.264），非 0 表示指定格式；
 *   - chroma 为 PF_CHROMA_420 时检查硬件 4:2:0 解码能力，为 PF_CHROMA_444 或 PF_CHROMA_444_STRICT 时检查硬件 4:4:4 解码能力；
 *   - 支持返回 PF_OK，该 GPU 不支持返回 PF_ERR_UNSUPPORTED，参数非法返回 PF_ERR_INVALID_ARGUMENT。
 * 供混合显卡（例如 AMD 核显驱动屏幕 + 独立显卡并存）控制端按需挑选具备目标硬解能力的适配器。
 */
PF_API pf_result pf_can_decode_d3d11(void *d3d11_device, pf_codec codec, pf_chroma chroma);

PF_API pf_result pf_session_create(const pf_session_config *config, pf_session **out_session);
PF_API void pf_session_destroy(pf_session *session); /* 传 NULL 是安全的。 */

/*
 * 等最多 timeout_ms 毫秒，取下一帧远程画面。
 * 解码在这个调用里、在调用方的线程上做，所以要在使用 d3d11_device 上屏的那个线程调用。
 * 屏幕没有变化时不会有新帧，返回 PF_NO_FRAME；此时上一帧仍然有效，可以继续拿来重画。
 */
PF_API pf_result pf_session_acquire_frame(pf_session *session, uint32_t timeout_ms, pf_frame *out_frame);

/* 最近一次失败的说明。返回的字符串归 session 所有，下一次调用 session 的函数后失效。 */
PF_API const char *pf_session_last_error(pf_session *session);

PF_API pf_result pf_session_get_stats(pf_session *session, pf_session_stats *out_stats);

/*
 * 从控制端音频抖动缓冲读取已解码 PCM（48 kHz 立体声 interleaved Float32，范围 [-1.0, 1.0]）。
 * 非阻塞，内部使用独立音频锁，可从独立音频播放线程（如 SDL3 AudioStream 回调/泵线程）与
 * pf_session_acquire_frame 并发调用。
 * out_pcm 容量至少为 max_frames * PF_AUDIO_CHANNELS 个 float；*out_frames 返回实际写入的样本帧数
 * （对端静音或缓冲尚未攒够起播帧时为 0，仍返回 PF_OK）。
 */
PF_API pf_result pf_session_read_audio(pf_session *session, float *out_pcm, uint32_t max_frames,
                                       uint32_t *out_frames);

/*
 * 非阻塞查询远端光标是否有比 last_serial 更新的变化（可每帧在主线程轮询，无更新时极低开销返回 PF_NO_FRAME）。
 * 有更新时填充 out_cursor；当 out_cursor->has_shape 非 0 时把 RGBA32 像素拷贝至 out_rgba（长度 width * height * 4）：
 * 若 out_rgba 为 NULL 或 out_rgba_cap 不足，则仅填 out_cursor 元数据并返回 PF_ERR_OUT_OF_MEMORY。
 */
PF_API pf_result pf_session_poll_cursor(pf_session *session, uint64_t last_serial, pf_cursor_shape *out_cursor,
                                        uint8_t *out_rgba, size_t out_rgba_cap);

/*
 * 键鼠输入（走经 AES-256-GCM 认证加密的自研 UDP 输入通道；每个包捎带最近尚未确认的事件，丢包免等重传）。
 * 会话尚未完成控制面认证时，合法调用会静默忽略并返回 PF_OK。
 *   - pf_session_send_pointer_motion：绝对指针位置，x / y 是远程画面坐标系下的像素坐标。
 *   - pf_session_send_pointer_relative：相对指针位移，dx / dy 为原始鼠标计数增量（向右/向下为正），用于 FPS/3D 游戏视角。
 *   - pf_session_send_pointer_button：鼠标按键，pressed 非 0 表示按下，0 表示松开。
 *   - pf_session_send_pointer_wheel：鼠标滚轮，dx 向右为正、dy 向上为正（单位同标准滚轮格数，支持小数平滑滚动）。
 *   - pf_session_send_key：物理按键，hid_scancode 为 USB HID Usage Page 0x07 扫描码（1..0xFFFF，同 SDL_Scancode），
 *     pressed 非 0 表示按下，flags 可带 PF_KEY_FLAG_REPEAT。
 */
PF_API pf_result pf_session_send_pointer_motion(pf_session *session, float x, float y);
PF_API pf_result pf_session_send_pointer_relative(pf_session *session, float dx, float dy);
PF_API pf_result pf_session_send_pointer_button(pf_session *session, pf_mouse_button button, uint32_t pressed);
PF_API pf_result pf_session_send_pointer_wheel(pf_session *session, float dx, float dy);
PF_API pf_result pf_session_send_key(pf_session *session, uint32_t hid_scancode, uint32_t pressed, uint32_t flags);

/*
 * 查询被控端通过控制流上报的显示器列表与当前活动屏幕索引（非阻塞，线程安全）。
 *   - out_displays 可为 NULL（仅查询总数与当前屏幕索引）。
 *   - out_count 输出总显示器数（即使 max_displays 小于总数，也写入实际拷贝数或总数：
 *     实际写入 min(total, max_displays) 项，*out_count 始终返回总显示器数）。
 *   - out_active_index 可为 NULL，非 NULL 时写入当前活动显示器索引。
 */
PF_API pf_result pf_session_get_displays(pf_session *session, pf_display_info *out_displays, uint32_t max_displays,
                                         uint32_t *out_count, uint32_t *out_active_index);

/*
 * 请求被控端热切换到指定显示器（display_index 对应 pf_display_info.index）。
 * 非阻塞，通过 QUIC 控制流发往被控端；被控端在采集线程安全切换输出并推送新画面和更新后的显示器列表。
 */
PF_API pf_result pf_session_select_display(pf_session *session, uint32_t display_index);

/*
 * 请求在当前会话中热切换画面编码格式（codec + chroma_444）。
 * 目标格式必须属于 pf_session_stats.common_format_mask（两端均支持硬件编解码），否则返回 PF_ERR_UNSUPPORTED。
 * 非阻塞，通过 QUIC 控制流发往被控端；被控端安全重建硬件编码器并立即下发新格式关键帧，控制端自动热切硬件解码器。
 */
PF_API pf_result pf_session_select_format(pf_session *session, pf_codec codec, uint32_t chroma_444);

/*
 * 通知被控端当前控制端显示画面区域的物理像素宽高（例如窗口缩放、最大化、全屏或跨 DPI 显示器移动后）。
 *   - width 与 height 均非 0 时，被控端按显示区域与被采集屏幕物理分辨率等比调整编码分辨率（最大为被控端物理分辨率）；
 *   - width 与 height 均为 0 时取消视口限制，恢复按被控端物理分辨率原样编码；
 *   - 仅其中一个为 0 时返回 PF_ERR_INVALID_ARGUMENT。
 * 非阻塞，内部自动合并高频拖拽窗口期间的连续尺寸变化并通过 QUIC 控制流发往被控端。
 */
PF_API pf_result pf_session_set_view_size(pf_session *session, uint32_t width, uint32_t height);

/*
 * 运行期动态调整当前会话的视频目标码率上限与 ABR 模式（零黑屏、不触发关键帧）：
 *   - bitrate_kbps：目标码率（kbps），0 表示恢复默认（PF_DEFAULT_BITRATE_KBPS），非 0 范围 [PF_MIN_BITRATE_KBPS, PF_MAX_BITRATE_KBPS]；
 *   - disable_abr：0 表示自适应码率（ABR，最高不超过 bitrate_kbps），非 0 表示固定码率（仍服从中继限速保护）。
 */
PF_API pf_result pf_session_set_bitrate(pf_session *session, uint32_t bitrate_kbps, uint32_t disable_abr);

/*
 * 查询被控端当前活动显示器支持的物理分辨率列表及修改状态（非阻塞，线程安全）。
 *   - out_modes 可为 NULL（仅查询总数与状态）；
 *   - out_count 输出总模式数；
 *   - out_modified / out_orig_width / out_orig_height 可为 NULL，非 NULL 时写入是否已在本会话内修改过系统分辨率及原始宽高。
 */
PF_API pf_result pf_session_get_display_modes(pf_session *session, pf_display_mode *out_modes, uint32_t max_modes,
                                              uint32_t *out_count, uint32_t *out_modified, uint32_t *out_orig_width,
                                              uint32_t *out_orig_height);

/*
 * 请求被控端热切换当前活动显示器的 Windows 系统物理分辨率（临时切换，断连或切屏时自动还原）：
 *   - width 与 height 均为 0 时恢复被控端连接前的原始物理分辨率；
 *   - refresh_hz 为 0 时由被控端挑选该分辨率下支持的最高刷新率。
 */
PF_API pf_result pf_session_set_display_mode(pf_session *session, uint32_t width, uint32_t height, uint32_t refresh_hz);

/*
 * 向处于锁屏状态的被控端发起一次性远程解锁请求（走 TLS 1.3 QUIC 加密控制流，被控端仅在内存中使用并立刻擦除，绝不落盘）：
 *   - kind：PF_UNLOCK_PASSWORD（输完按回车）或 PF_UNLOCK_PIN（不额外按回车）；
 *   - secret_utf8 / byte_len：UTF-8 解锁凭据（1..PF_MAX_UNLOCK_SECRET_BYTES；当 send_sas 非 0 时允许为空以仅发 Ctrl+Alt+Del）；
 *   - send_sas：非 0 时先触发系统 SAS（Ctrl+Alt+Del）再注入凭据。
 */
PF_API pf_result pf_session_unlock_remote(pf_session *session, pf_unlock_kind kind, const char *secret_utf8,
                                          size_t byte_len, uint32_t send_sas);

/*
 * 主动向远端发送一条 UTF-8 文本剪贴板消息（长度上限 PF_MAX_CLIPBOARD_BYTES）。
 * 未开启剪贴板同步或尚未认证时静默忽略并返回 PF_OK。
 */
PF_API pf_result pf_session_send_clipboard_text(pf_session *session, const char *utf8_text, size_t byte_len);

/* 运行期动态绑定或解绑原生渲染窗口（Android 上传入 ANativeWindow*，Surface 销毁/切后台时传 NULL）。
 * 保持 QUIC 控制面与会话不断连；绑回新窗口时优先原地换绑，不支持时自动请求关键帧重建硬解器。 */
PF_API pf_result pf_session_set_native_window(pf_session *session, void *native_window);

/* 非阻塞拉取比 last_serial 更新的远端剪贴板 UTF-8 文本（供 Android 等由上层托管系统剪贴板的平台轮询）。
 * 无更新返回 PF_NO_FRAME；有更新时写入 *out_serial 与 *out_byte_len：
 * 若 out_utf8 == NULL 或 capacity <= byte_len（需含结尾 '\0'），返回 PF_ERR_OUT_OF_MEMORY；否则拷贝并以 '\0' 结尾返回 PF_OK。 */
PF_API pf_result pf_session_poll_clipboard_text(pf_session *session, uint64_t last_serial, uint64_t *out_serial,
                                                char *out_utf8, size_t capacity, size_t *out_byte_len);

/*
 * 请求开启或关闭被控端 100% 纯黑物理隐私屏（Windows 10 2004+ 基于 WDA_EXCLUDEFROMCAPTURE，不影响远控采集画面；
 * 会话断连、心跳超时或被控端按下物理 Ctrl+Alt+P 时自动立即解除）。
 */
PF_API pf_result pf_session_set_privacy_screen(pf_session *session, uint32_t enabled);

/*
 * 将一组本地文件或文件夹路径（UTF-8）经 QUIC 独立单向数据流异步流式传输至被控端 Downloads\Playfast 目录，
 * 并在落盘完成后自动挂载到被控端系统文件剪贴板（不阻塞 Stream 0 控制流与 60fps 音视频）。
 */
PF_API pf_result pf_session_send_dropped_paths(pf_session *session, const char *const *utf8_paths,
                                               uint32_t path_count);

/*
 * 起一个被控端。成功返回时已经在听端口，采集和编码器也已经建好（建不起来会在这里失败）；
 * 之后的工作都在 core 自己的线程上做。没有控制端连着时不采集也不编码。
 */
PF_API pf_result pf_host_create(const pf_host_config *config, pf_host **out_host);
/* 可选地接收启动失败的 UTF-8 详情；失败时没有可传给 pf_host_last_error 的句柄。 */
PF_API pf_result pf_host_create_with_error(const pf_host_config *config, pf_host **out_host,
                                           char *detail, size_t capacity);
PF_API void pf_host_destroy(pf_host *host); /* 传 NULL 是安全的。 */

/*
 * 主动断开当前正在连接的控制端（被控端自身保持运行、继续等待新连接）。
 * 没有活跃连接时直接返回 PF_OK。
 */
PF_API pf_result pf_host_disconnect_client(pf_host *host);

/*
 * 取当前状态。采集或编码出了恢复不了的错时返回 PF_ERR_DEVICE（out_status 照样会填），
 * 这之后被控端不会再发画面，应该销毁它。
 */
PF_API pf_result pf_host_get_status(pf_host *host, pf_host_status *out_status);

/* 最近一次失败的说明。返回的字符串归 host 所有，下一次调用 host 的函数后失效。 */
PF_API const char *pf_host_last_error(pf_host *host);

#ifdef __cplusplus
}
#endif

#endif /* PLAYFAST_CORE_H */
