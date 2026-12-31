/* C API 的参数检查。不碰显卡，哪台机器上都能跑；真正的采集 / 编解码在 loopback_smoke 里测。 */
#include "playfast/core.h"
#include "playfast/agent.h"

#include <stdio.h>
#include <string.h>

#define CHECK(cond)                                                        \
    do {                                                                   \
        if (!(cond)) {                                                     \
            fprintf(stderr, "FAILED: %s (line %d)\n", #cond, __LINE__);    \
            return 1;                                                      \
        }                                                                  \
    } while (0)

static int log_count = 0;

static void count_log(pf_log_level level, const char *message, void *user)
{
    (void)level;
    (void)message;
    (void)user;
    ++log_count;
}

static void noop_input(const pf_input_event *event, void *user)
{
    (void)event;
    (void)user;
}

int main(void)
{
    pf_session *session = NULL;
    pf_session_config config = {0};
    pf_frame frame = {0};
    pf_output_info output = {0};
    pf_session_stats stats = {0};
    pf_host *host = NULL;
    pf_host_config host_config = {0};
    pf_host_status host_status = {0};
    pf_host_identity identity = {0};
    pf_cursor_shape cursor = {0};
    int dummy_device = 0;
    int64_t t0 = 0;
    int64_t t1 = 0;
    pf_result result = PF_OK;

    CHECK(pf_version_string() != NULL && pf_version_string()[0] != '\0');
    CHECK(pf_result_string(PF_NO_FRAME) != NULL);
    CHECK(pf_result_string(PF_ERR_AUTH) != NULL);
    CHECK(strcmp(pf_result_string(PF_ERR_BUSY), "remote host is busy") == 0);
    CHECK(pf_result_string((pf_result)-12345) != NULL);

    t0 = pf_clock_now_us();
    t1 = pf_clock_now_us();
    CHECK(t0 > 0 && t1 >= t0);

    pf_set_log_callback(count_log, NULL);

    /* pf_session_create 的参数检查：这些都在碰设备之前就该被拒绝。 */
    CHECK(pf_session_create(NULL, &session) == PF_ERR_INVALID_ARGUMENT);
    {
        uint32_t kind = 0;
        size_t out_size = 0;
        CHECK(pf_session_agent_send(NULL, PF_AGENT_MSG_WS_JSON, NULL, 0) == PF_ERR_INVALID_ARGUMENT);
        CHECK(pf_session_agent_recv(NULL, &kind, NULL, 0, &out_size) == PF_ERR_INVALID_ARGUMENT);
    }
    CHECK(pf_session_create(&config, &session) == PF_ERR_INVALID_ARGUMENT); /* host 为空 */
    config.host = "test-host";
    CHECK(pf_session_create(&config, &session) == PF_ERR_INVALID_ARGUMENT); /* 没给设备 */
    config.d3d11_device = &dummy_device;
    CHECK(pf_session_create(&config, NULL) == PF_ERR_INVALID_ARGUMENT);
    /* 非回环必须给合法的 8 位数字/英文校验码。 */
    CHECK(pf_session_create(&config, &session) == PF_ERR_INVALID_ARGUMENT);
    config.access_code = "short";
    CHECK(pf_session_create(&config, &session) == PF_ERR_INVALID_ARGUMENT);
    config.access_code = "Ab12!d34";
    CHECK(pf_session_create(&config, &session) == PF_ERR_INVALID_ARGUMENT);
    /* 可选设备 ID / 指纹给非法格式时也必须在碰设备之前拒绝。 */
    config.access_code = "Ab12Cd34";
    config.device_id = "000000000";
    CHECK(pf_session_create(&config, &session) == PF_ERR_INVALID_ARGUMENT);
    config.device_id = "12345678";
    CHECK(pf_session_create(&config, &session) == PF_ERR_INVALID_ARGUMENT);
    config.device_id = NULL;
    config.cert_fingerprint = "not-a-64-hex-sha256";
    CHECK(pf_session_create(&config, &session) == PF_ERR_INVALID_ARGUMENT);
    config.cert_fingerprint = NULL;
    config.codec = (pf_codec)99;
    CHECK(pf_session_create(&config, &session) == PF_ERR_INVALID_ARGUMENT);
    config.codec = (pf_codec)0;
    config.d3d11_device = NULL;
    config.host = "";
    CHECK(pf_session_create(&config, &session) == PF_ERR_INVALID_ARGUMENT);
    CHECK(session == NULL);

    /* 传 NULL 与非法参数检查 */
    {
        float pcm[4] = {0};
        uint32_t audio_frames = 123;
        CHECK(pf_session_read_audio(NULL, pcm, 2u, &audio_frames) == PF_ERR_INVALID_ARGUMENT);
        CHECK(audio_frames == 0u);
        CHECK(pf_session_read_audio(NULL, NULL, 2u, NULL) == PF_ERR_INVALID_ARGUMENT);
    }
    CHECK(pf_session_acquire_frame(NULL, 0, &frame) == PF_ERR_INVALID_ARGUMENT);
    CHECK(pf_session_send_pointer_motion(NULL, 0.0f, 0.0f) == PF_ERR_INVALID_ARGUMENT);
    CHECK(pf_session_send_pointer_relative(NULL, 1.0f, -1.0f) == PF_ERR_INVALID_ARGUMENT);
    CHECK(pf_session_send_pointer_button(NULL, PF_MOUSE_BUTTON_LEFT, 1u) == PF_ERR_INVALID_ARGUMENT);
    CHECK(pf_session_send_pointer_wheel(NULL, 0.0f, 1.0f) == PF_ERR_INVALID_ARGUMENT);
    CHECK(pf_session_send_key(NULL, 4u, 1u, 0u) == PF_ERR_INVALID_ARGUMENT);
    CHECK(pf_session_send_key(NULL, 4u, 1u, PF_KEY_FLAG_REPEAT) == PF_ERR_INVALID_ARGUMENT);
    CHECK(pf_session_poll_cursor(NULL, 0u, &cursor, NULL, 0u) == PF_ERR_INVALID_ARGUMENT);
    CHECK(pf_session_poll_cursor(NULL, 0u, NULL, NULL, 0u) == PF_ERR_INVALID_ARGUMENT);
    CHECK(cursor.relative_mode == 0u);
    {
        uint64_t clip_serial = 0;
        size_t clip_len = 0;
        char clip_buf[8] = {0};
        CHECK(pf_session_set_native_window(NULL, NULL) == PF_ERR_INVALID_ARGUMENT);
        CHECK(pf_session_poll_clipboard_text(NULL, 0u, &clip_serial, clip_buf, sizeof(clip_buf), &clip_len)
              == PF_ERR_INVALID_ARGUMENT);
    }
    _Static_assert(PF_FRAME_FORMAT_ANDROID_SURFACE == 4, "android surface frame format must be 4");
    _Static_assert(PF_DEFAULT_LOCAL_INPUT_HOLD_MS == 5000u, "default local input hold must be 5000ms");
    _Static_assert(PF_MAX_CURSOR_DIMENSION == 256u, "max cursor dimension must be 256");
    _Static_assert(PF_INPUT_BLOCK_LOCAL_USER != PF_INPUT_BLOCK_NONE, "local user block reason must be distinct");
    _Static_assert(PF_INPUT_BLOCK_DESKTOP_INACCESSIBLE == 4, "desktop inaccessible block reason must be 4");
    CHECK(pf_session_last_error(NULL) != NULL);
    CHECK(pf_session_get_stats(NULL, &stats) == PF_ERR_INVALID_ARGUMENT);
    pf_session_destroy(NULL);
    CHECK(pf_result_string(PF_ERR_CONNECTION) != NULL);

    /* 被控端的参数检查：这些也都在碰设备和端口之前就该被拒绝。 */
    host_config.on_input = noop_input;
    host_config.on_input_user = NULL;
    CHECK(pf_host_create(NULL, &host) == PF_ERR_INVALID_ARGUMENT);
    CHECK(pf_host_create(&host_config, NULL) == PF_ERR_INVALID_ARGUMENT);
    host_config.device_id = "12345678"; /* 不足 9 位 */
    CHECK(pf_host_create(&host_config, &host) == PF_ERR_INVALID_ARGUMENT);
    host_config.device_id = "000000000"; /* 全 0 非法 */
    CHECK(pf_host_create(&host_config, &host) == PF_ERR_INVALID_ARGUMENT);
    host_config.device_id = NULL;
    host_config.access_code = "1234567"; /* 不是 8 位 */
    CHECK(pf_host_create(&host_config, &host) == PF_ERR_INVALID_ARGUMENT);
    host_config.access_code = NULL;
    host_config.codec = (pf_codec)99;
    result = pf_host_create(&host_config, &host);
    CHECK(result == PF_ERR_INVALID_ARGUMENT || result == PF_ERR_UNSUPPORTED);
    host_config.codec = (pf_codec)0;
    host_config.capture_output = 100000;
    result = pf_host_create(&host_config, &host);
    CHECK(result == PF_ERR_NOT_FOUND || result == PF_ERR_UNSUPPORTED);
    CHECK(host == NULL);
    CHECK(pf_host_get_status(NULL, &host_status) == PF_ERR_INVALID_ARGUMENT);
    CHECK(pf_host_last_error(NULL) != NULL);
    pf_host_destroy(NULL);

    /* 持久身份 C API 的参数检查（不碰磁盘）。 */
    CHECK(pf_get_host_identity(NULL, NULL) == PF_ERR_INVALID_ARGUMENT);
    CHECK(pf_set_host_identity(NULL, NULL, NULL) == PF_ERR_INVALID_ARGUMENT);
    CHECK(pf_set_host_identity(NULL, "12345678", NULL) == PF_ERR_INVALID_ARGUMENT);
    CHECK(pf_set_host_identity(NULL, "000000000", NULL) == PF_ERR_INVALID_ARGUMENT);
    CHECK(pf_set_host_identity(NULL, "12345678a", NULL) == PF_ERR_INVALID_ARGUMENT);
    CHECK(pf_set_host_identity(NULL, NULL, "short") == PF_ERR_INVALID_ARGUMENT);
    CHECK(pf_set_host_identity(NULL, NULL, "bad!code") == PF_ERR_INVALID_ARGUMENT);
    (void)identity;

    /* 枚举输出：有没有屏幕都不能崩，越界要报 NOT_FOUND（没实现的平台报 UNSUPPORTED）。 */
    CHECK(pf_get_capture_output(0, NULL) == PF_ERR_INVALID_ARGUMENT);
    CHECK(pf_can_decode_d3d11(NULL, (pf_codec)0, PF_CHROMA_420) == PF_ERR_INVALID_ARGUMENT);
    CHECK(pf_can_decode_d3d11(&dummy_device, (pf_codec)99, PF_CHROMA_420) == PF_ERR_INVALID_ARGUMENT);
    CHECK(pf_can_decode_d3d11(&dummy_device, PF_CODEC_HEVC, (pf_chroma)99) == PF_ERR_INVALID_ARGUMENT);
    result = pf_get_capture_output(0, &output);
    CHECK(result == PF_OK || result == PF_ERR_NOT_FOUND || result == PF_ERR_UNSUPPORTED);
    if (result == PF_OK) {
        CHECK(output.width > 0 && output.height > 0 && output.name[0] != '\0');
    }
    result = pf_get_capture_output(100000, &output);
    CHECK(result == PF_ERR_NOT_FOUND || result == PF_ERR_UNSUPPORTED);

    pf_set_log_callback(NULL, NULL);

    puts("core smoke test passed");
    return 0;
}
