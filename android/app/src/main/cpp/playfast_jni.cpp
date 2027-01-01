// Playfast Android JNI 桥接层（打包进单一 libplayfast_jni.so）。
// 职责：
//   - 注册 Android logcat 日志转发（严格不打印配对码与 server_key）；
//   - 接收 Kotlin MediaCodecList 精确验证后的纯硬件解码器组件名；
//   - 在 C++ 层透明注入内置默认信令/中继服务器（pf::builtin_server_*），永不把内置密钥明文暴露给 JVM/UI；
//   - 托管 pf_session、高频渲染泵线程（零拷贝直出 ANativeWindow*）、AAudioPlayer 与 AAudioMicCapture。

#include "aaudio_mic_capture.h"
#include "aaudio_player.h"

#include "android/mediacodec_decoder.h"
#include "net/server_account_client.h"
#include "playfast/agent.h"
#include "playfast/builtin_server.h"
#include "playfast/core.h"

#include <android/log.h>
#include <android/native_window_jni.h>
#include <jni.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

constexpr const char *kLogTag = "PlayfastCore";

void android_log_sink(pf_log_level level, const char *message, void *)
{
    int prio = ANDROID_LOG_INFO;
    if (level == PF_LOG_WARNING) {
        prio = ANDROID_LOG_WARN;
    } else if (level == PF_LOG_ERROR) {
        prio = ANDROID_LOG_ERROR;
    }
    __android_log_print(prio, kLogTag, "%s", message != nullptr ? message : "");
}

std::string jstring_to_utf8(JNIEnv *env, jstring str)
{
    if (env == nullptr || str == nullptr) {
        return {};
    }
    const char *chars = env->GetStringUTFChars(str, nullptr);
    if (chars == nullptr) {
        return {};
    }
    std::string out(chars);
    env->ReleaseStringUTFChars(str, chars);
    return out;
}

void secure_wipe(std::string &s)
{
    if (!s.empty()) {
        volatile char *p = s.data();
        for (size_t i = 0; i < s.size(); ++i) {
            p[i] = 0;
        }
        s.clear();
    }
}

std::string bytes_to_utf8(JNIEnv *env, jbyteArray arr)
{
    if (env == nullptr || arr == nullptr) {
        return {};
    }
    const jsize len = env->GetArrayLength(arr);
    if (len <= 0) {
        return {};
    }
    std::string out(static_cast<size_t>(len), '\0');
    env->GetByteArrayRegion(arr, 0, len, reinterpret_cast<jbyte *>(out.data()));
    return out;
}

jbyteArray utf8_to_bytes_wiped(JNIEnv *env, std::string &s)
{
    const jsize len = static_cast<jsize>(s.size());
    jbyteArray out = env->NewByteArray(len);
    if (out != nullptr && len > 0) {
        env->SetByteArrayRegion(out, 0, len, reinterpret_cast<const jbyte *>(s.data()));
    }
    secure_wipe(s);
    return out;
}

struct SessionHandle {
    pf_session *session = nullptr;
    pf::app::AAudioPlayer audio_out;
    pf::app::AAudioMicCapture mic_in;

    std::atomic<bool> stop_pump{false};
    std::thread pump_thread;

    std::atomic<uint32_t> frame_width{0};
    std::atomic<uint32_t> frame_height{0};
    std::atomic<int64_t> last_decode_us{0};
    std::atomic<int64_t> frames_rendered{0};
    std::atomic<int32_t> last_error_code{PF_OK};
    std::atomic<int64_t> last_fps_x10{0};

    std::mutex err_mutex;
    std::string last_error_text;

    ~SessionHandle() { shutdown(); }

    void set_error(int32_t code, const std::string &msg)
    {
        last_error_code.store(code, std::memory_order_release);
        const std::lock_guard<std::mutex> lock(err_mutex);
        last_error_text = msg;
    }

    void start_pump()
    {
        stop_pump.store(false, std::memory_order_release);
        pump_thread = std::thread([this] {
            int64_t fps_window_start = pf_clock_now_us();
            int64_t fps_frames = 0;
            while (!stop_pump.load(std::memory_order_acquire)) {
                pf_frame frame{};
                const pf_result rv = pf_session_acquire_frame(session, 16, &frame);
                if (rv == PF_OK) {
                    if (frame.width > 0 && frame.height > 0) {
                        frame_width.store(frame.width, std::memory_order_release);
                        frame_height.store(frame.height, std::memory_order_release);
                    }
                    if (frame.timing.decoded_us > frame.timing.received_us && frame.timing.received_us > 0) {
                        last_decode_us.store(frame.timing.decoded_us - frame.timing.received_us,
                                             std::memory_order_release);
                    }
                    frames_rendered.fetch_add(1, std::memory_order_relaxed);
                    ++fps_frames;
                    const int64_t now = pf_clock_now_us();
                    if (now - fps_window_start >= 1000000) {
                        const int64_t fps_x10 = (fps_frames * 10000000ll) / std::max<int64_t>(now - fps_window_start, 1);
                        last_fps_x10.store(fps_x10, std::memory_order_release);
                        fps_frames = 0;
                        fps_window_start = now;
                    }
                    last_error_code.store(PF_OK, std::memory_order_release);
                } else if (rv == PF_NO_FRAME) {
                    const int64_t now = pf_clock_now_us();
                    if (now - fps_window_start >= 1000000) {
                        const int64_t fps_x10 = (fps_frames * 10000000ll) / std::max<int64_t>(now - fps_window_start, 1);
                        last_fps_x10.store(fps_x10, std::memory_order_release);
                        fps_frames = 0;
                        fps_window_start = now;
                    }
                } else {
                    const char *err = pf_session_last_error(session);
                    set_error(static_cast<int32_t>(rv), err != nullptr ? err : pf_result_string(rv));
                    if (rv == PF_ERR_AUTH || rv == PF_ERR_BUSY || rv == PF_ERR_UNSUPPORTED || rv == PF_ERR_DEVICE
                        || rv == PF_ERR_CONNECTION || rv == PF_ERR_NOT_FOUND) {
                        break;
                    }
                    std::this_thread::sleep_for(std::chrono::milliseconds(10));
                }
            }
        });
    }

    void shutdown()
    {
        mic_in.stop();
        audio_out.stop();
        stop_pump.store(true, std::memory_order_release);
        if (pump_thread.joinable()) {
            pump_thread.join();
        }
        if (session != nullptr) {
            pf_session_destroy(session);
            session = nullptr;
        }
    }
};

SessionHandle *from_handle(jlong h)
{
    return reinterpret_cast<SessionHandle *>(h);
}

std::string format_result_error(pf_result rv)
{
    const char *s = pf_result_string(rv);
    return s != nullptr ? s : "unknown error";
}

} // namespace

extern "C" {

JNIEXPORT jint JNICALL JNI_OnLoad(JavaVM *, void *)
{
    pf_set_log_callback(&android_log_sink, nullptr);
    __android_log_print(ANDROID_LOG_INFO, kLogTag, "libplayfast_jni loaded (version=%s)", pf_version_string());
    return JNI_VERSION_1_6;
}

JNIEXPORT void JNICALL
Java_com_playfast_android_nativebridge_PlayfastNative_nativeRegisterHardwareDecoders(
    JNIEnv *env, jclass, jstring h264_name, jstring hevc_name, jstring av1_name)
{
    const std::string h264 = jstring_to_utf8(env, h264_name);
    const std::string hevc = jstring_to_utf8(env, hevc_name);
    const std::string av1 = jstring_to_utf8(env, av1_name);
    pf::android::set_verified_hw_decoder_names(h264.c_str(), hevc.c_str(), av1.c_str());
}

JNIEXPORT jint JNICALL
Java_com_playfast_android_nativebridge_PlayfastNative_nativeGetHwDecoderMask(JNIEnv *, jclass)
{
    return static_cast<jint>(pf::android::probe_mediacodec_hw_codecs());
}

JNIEXPORT jboolean JNICALL
Java_com_playfast_android_nativebridge_PlayfastNative_nativeHasBuiltinServer(JNIEnv *, jclass)
{
    return pf::has_builtin_server() ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jstring JNICALL
Java_com_playfast_android_nativebridge_PlayfastNative_nativeBuiltinServerAddress(JNIEnv *env, jclass)
{
    const std::string_view addr = pf::builtin_server_address();
    return env->NewStringUTF(std::string(addr).c_str());
}

JNIEXPORT jstring JNICALL
Java_com_playfast_android_nativebridge_PlayfastNative_nativeVersionString(JNIEnv *env, jclass)
{
    return env->NewStringUTF(pf_version_string());
}

JNIEXPORT jlong JNICALL
Java_com_playfast_android_nativebridge_PlayfastNative_nativeCreateSession(
    JNIEnv *env, jclass,
    jstring host_or_id,
    jstring access_code,
    jstring cert_fingerprint,
    jstring custom_server_address,
    jstring custom_server_key,
    jboolean use_server_mode,
    jboolean force_relay,
    jint preferred_codec,
    jint bitrate_kbps,
    jboolean disable_abr,
    jint view_width,
    jint view_height,
    jboolean disable_audio,
    jobject surface,
    jintArray out_error_code)
{
    auto write_err = [&](int32_t code) {
        if (out_error_code != nullptr && env->GetArrayLength(out_error_code) >= 1) {
            jint val = code;
            env->SetIntArrayRegion(out_error_code, 0, 1, &val);
        }
    };

    const std::string host = jstring_to_utf8(env, host_or_id);
    std::string code = jstring_to_utf8(env, access_code);
    const std::string fp = jstring_to_utf8(env, cert_fingerprint);
    std::string srv_addr = jstring_to_utf8(env, custom_server_address);
    std::string srv_key = jstring_to_utf8(env, custom_server_key);

    pf_session_config cfg{};
    cfg.host = host.c_str();
    cfg.access_code = code.c_str();
    cfg.cert_fingerprint = fp.empty() ? nullptr : fp.c_str();
    cfg.codec = static_cast<pf_codec>(preferred_codec);
    cfg.chroma = PF_CHROMA_420;
    cfg.bitrate_kbps = bitrate_kbps > 0 ? static_cast<uint32_t>(bitrate_kbps) : 0u;
    cfg.disable_abr = disable_abr ? 1u : 0u;
    cfg.force_relay = force_relay ? 1u : 0u;
    cfg.disable_audio = disable_audio ? 1u : 0u;
    if (view_width > 0 && view_height > 0) {
        cfg.view_width = static_cast<uint32_t>(view_width);
        cfg.view_height = static_cast<uint32_t>(view_height);
    }

    // 服务器模式：使用已登录服务器账号颁发的控制端信令凭据（pfc_...）与 UDP 信令地址。
    std::string effective_addr;
    std::string effective_key;
    if (use_server_mode) {
        cfg.device_id = host.c_str();
        effective_addr = !srv_addr.empty()
            ? srv_addr
            : (pf::has_builtin_server() ? std::string(pf::builtin_server_address()) : std::string{});
        if (!effective_addr.empty() && !srv_key.empty()) {
            effective_key = srv_key;
        } else {
            __android_log_print(ANDROID_LOG_ERROR, kLogTag,
                                "nativeCreateSession failed: server mode requested without active logged-in server signal token");
            secure_wipe(code);
            secure_wipe(srv_key);
            write_err(PF_ERR_AUTH);
            return 0;
        }
        cfg.server_address = effective_addr.c_str();
        cfg.server_key = effective_key.c_str();
    }

    ANativeWindow *win = nullptr;
    if (surface != nullptr) {
        win = ANativeWindow_fromSurface(env, surface);
        cfg.native_window = win;
    }

    pf_session *session = nullptr;
    const pf_result rv = pf_session_create(&cfg, &session);

    if (win != nullptr) {
        ANativeWindow_release(win); // pf_session 已自行 ANativeWindow_acquire
    }
    secure_wipe(code);
    secure_wipe(srv_key);
    secure_wipe(effective_key);

    if (rv != PF_OK || session == nullptr) {
        write_err(static_cast<int32_t>(rv));
        __android_log_print(ANDROID_LOG_ERROR, kLogTag, "nativeCreateSession failed: %d (%s)",
                            static_cast<int>(rv), format_result_error(rv).c_str());
        return 0;
    }

    auto handle = std::make_unique<SessionHandle>();
    handle->session = session;
    if (!disable_audio) {
        handle->audio_out.start(session);
    }
    handle->start_pump();
    write_err(PF_OK);
    return reinterpret_cast<jlong>(handle.release());
}

JNIEXPORT void JNICALL
Java_com_playfast_android_nativebridge_PlayfastNative_nativeDestroySession(JNIEnv *, jclass, jlong handle_ptr)
{
    auto *h = from_handle(handle_ptr);
    delete h;
}

JNIEXPORT jint JNICALL
Java_com_playfast_android_nativebridge_PlayfastNative_nativeSetSurface(
    JNIEnv *env, jclass, jlong handle_ptr, jobject surface)
{
    auto *h = from_handle(handle_ptr);
    if (h == nullptr || h->session == nullptr) {
        return PF_ERR_INVALID_ARGUMENT;
    }
    ANativeWindow *win = (surface != nullptr) ? ANativeWindow_fromSurface(env, surface) : nullptr;
    const pf_result rv = pf_session_set_native_window(h->session, win);
    if (win != nullptr) {
        ANativeWindow_release(win);
    }
    return static_cast<jint>(rv);
}

JNIEXPORT void JNICALL
Java_com_playfast_android_nativebridge_PlayfastNative_nativeSetViewSize(
    JNIEnv *, jclass, jlong handle_ptr, jint width, jint height)
{
    auto *h = from_handle(handle_ptr);
    if (h == nullptr || h->session == nullptr) {
        return;
    }
    if ((width == 0 && height == 0) || (width > 0 && height > 0)) {
        pf_session_set_view_size(h->session, static_cast<uint32_t>(width), static_cast<uint32_t>(height));
    }
}

JNIEXPORT jint JNICALL
Java_com_playfast_android_nativebridge_PlayfastNative_nativeSetBitrate(
    JNIEnv *, jclass, jlong handle_ptr, jint bitrate_kbps, jboolean disable_abr)
{
    auto *h = from_handle(handle_ptr);
    if (h == nullptr || h->session == nullptr) {
        return PF_ERR_INVALID_ARGUMENT;
    }
    const uint32_t kbps = bitrate_kbps > 0 ? static_cast<uint32_t>(bitrate_kbps) : 0u;
    return static_cast<jint>(pf_session_set_bitrate(h->session, kbps, disable_abr == JNI_TRUE ? 1u : 0u));
}

JNIEXPORT jint JNICALL
Java_com_playfast_android_nativebridge_PlayfastNative_nativeSetDisplayMode(
    JNIEnv *, jclass, jlong handle_ptr, jint width, jint height, jint refresh_hz)
{
    auto *h = from_handle(handle_ptr);
    if (h == nullptr || h->session == nullptr || width < 0 || height < 0 || refresh_hz < 0) {
        return PF_ERR_INVALID_ARGUMENT;
    }
    return static_cast<jint>(pf_session_set_display_mode(
        h->session, static_cast<uint32_t>(width), static_cast<uint32_t>(height), static_cast<uint32_t>(refresh_hz)));
}

JNIEXPORT jint JNICALL
Java_com_playfast_android_nativebridge_PlayfastNative_nativeSetPrivacyScreen(
    JNIEnv *, jclass, jlong handle_ptr, jboolean enabled)
{
    auto *h = from_handle(handle_ptr);
    if (h == nullptr || h->session == nullptr) {
        return PF_ERR_INVALID_ARGUMENT;
    }
    return static_cast<jint>(pf_session_set_privacy_screen(h->session, enabled == JNI_TRUE ? 1u : 0u));
}

JNIEXPORT jint JNICALL
Java_com_playfast_android_nativebridge_PlayfastNative_nativeUnlockRemote(
    JNIEnv *env, jclass, jlong handle_ptr, jint kind, jbyteArray secret_utf8, jboolean send_sas)
{
    auto *h = from_handle(handle_ptr);
    if (h == nullptr || h->session == nullptr) {
        return PF_ERR_INVALID_ARGUMENT;
    }
    std::string secret;
    if (secret_utf8 != nullptr) {
        const jsize len = env->GetArrayLength(secret_utf8);
        if (len > 0) {
            if (static_cast<size_t>(len) > PF_MAX_UNLOCK_SECRET_BYTES) {
                return PF_ERR_INVALID_ARGUMENT;
            }
            secret.resize(static_cast<size_t>(len));
            env->GetByteArrayRegion(secret_utf8, 0, len, reinterpret_cast<jbyte *>(secret.data()));
        }
    }
    const pf_unlock_kind k = (kind == PF_UNLOCK_PIN) ? PF_UNLOCK_PIN : PF_UNLOCK_PASSWORD;
    const pf_result rv = pf_session_unlock_remote(h->session, k, secret.data(), secret.size(),
                                                  send_sas == JNI_TRUE ? 1u : 0u);
    secure_wipe(secret);
    return static_cast<jint>(rv);
}

JNIEXPORT jintArray JNICALL
Java_com_playfast_android_nativebridge_PlayfastNative_nativeGetDisplayModes(
    JNIEnv *env, jclass, jlong handle_ptr, jintArray out_meta)
{
    auto *h = from_handle(handle_ptr);
    if (h == nullptr || h->session == nullptr) {
        return nullptr;
    }
    pf_display_mode modes[PF_MAX_DISPLAY_MODES]{};
    uint32_t count = 0;
    uint32_t modified = 0;
    uint32_t orig_w = 0;
    uint32_t orig_h = 0;
    if (pf_session_get_display_modes(h->session, modes, PF_MAX_DISPLAY_MODES, &count, &modified, &orig_w, &orig_h)
        != PF_OK) {
        return nullptr;
    }
    if (out_meta != nullptr && env->GetArrayLength(out_meta) >= 3) {
        const jint meta[3] = {static_cast<jint>(modified), static_cast<jint>(orig_w), static_cast<jint>(orig_h)};
        env->SetIntArrayRegion(out_meta, 0, 3, meta);
    }
    const uint32_t n = std::min<uint32_t>(count, PF_MAX_DISPLAY_MODES);
    jintArray arr = env->NewIntArray(static_cast<jsize>(n * 3u));
    if (arr == nullptr) {
        return nullptr;
    }
    if (n > 0) {
        std::vector<jint> flat;
        flat.reserve(static_cast<size_t>(n) * 3u);
        for (uint32_t i = 0; i < n; ++i) {
            flat.push_back(static_cast<jint>(modes[i].width));
            flat.push_back(static_cast<jint>(modes[i].height));
            flat.push_back(static_cast<jint>(modes[i].refresh_hz));
        }
        env->SetIntArrayRegion(arr, 0, static_cast<jsize>(flat.size()), flat.data());
    }
    return arr;
}

JNIEXPORT void JNICALL
Java_com_playfast_android_nativebridge_PlayfastNative_nativeSetAudioMuted(
    JNIEnv *, jclass, jlong handle_ptr, jboolean muted)
{
    auto *h = from_handle(handle_ptr);
    if (h != nullptr) {
        h->audio_out.set_muted(muted == JNI_TRUE);
    }
}

JNIEXPORT void JNICALL
Java_com_playfast_android_nativebridge_PlayfastNative_nativeSetAudioActive(
    JNIEnv *, jclass, jlong handle_ptr, jboolean active)
{
    auto *h = from_handle(handle_ptr);
    if (h == nullptr || h->session == nullptr) {
        return;
    }
    if (active == JNI_TRUE) {
        h->audio_out.start(h->session);
    } else {
        h->audio_out.stop();
    }
}

JNIEXPORT void JNICALL
Java_com_playfast_android_nativebridge_PlayfastNative_nativeSendPointerMotion(
    JNIEnv *, jclass, jlong handle_ptr, jfloat x, jfloat y)
{
    auto *h = from_handle(handle_ptr);
    if (h != nullptr && h->session != nullptr) {
        pf_session_send_pointer_motion(h->session, x, y);
    }
}

JNIEXPORT void JNICALL
Java_com_playfast_android_nativebridge_PlayfastNative_nativeSendPointerRelative(
    JNIEnv *, jclass, jlong handle_ptr, jfloat dx, jfloat dy)
{
    auto *h = from_handle(handle_ptr);
    if (h != nullptr && h->session != nullptr) {
        pf_session_send_pointer_relative(h->session, dx, dy);
    }
}

JNIEXPORT void JNICALL
Java_com_playfast_android_nativebridge_PlayfastNative_nativeSendPointerButton(
    JNIEnv *, jclass, jlong handle_ptr, jint button, jboolean pressed)
{
    auto *h = from_handle(handle_ptr);
    if (h != nullptr && h->session != nullptr) {
        pf_session_send_pointer_button(h->session, static_cast<pf_mouse_button>(button), pressed ? 1u : 0u);
    }
}

JNIEXPORT void JNICALL
Java_com_playfast_android_nativebridge_PlayfastNative_nativeSendPointerWheel(
    JNIEnv *, jclass, jlong handle_ptr, jfloat dx, jfloat dy)
{
    auto *h = from_handle(handle_ptr);
    if (h != nullptr && h->session != nullptr) {
        pf_session_send_pointer_wheel(h->session, dx, dy);
    }
}

JNIEXPORT void JNICALL
Java_com_playfast_android_nativebridge_PlayfastNative_nativeSendKey(
    JNIEnv *, jclass, jlong handle_ptr, jint hid_scancode, jboolean pressed, jint flags)
{
    auto *h = from_handle(handle_ptr);
    if (h != nullptr && h->session != nullptr && hid_scancode > 0) {
        pf_session_send_key(h->session, static_cast<uint32_t>(hid_scancode), pressed ? 1u : 0u,
                            static_cast<uint32_t>(flags));
    }
}

JNIEXPORT jint JNICALL
Java_com_playfast_android_nativebridge_PlayfastNative_nativeSendClipboardText(
    JNIEnv *env, jclass, jlong handle_ptr, jbyteArray utf8_text)
{
    auto *h = from_handle(handle_ptr);
    if (h == nullptr || h->session == nullptr) {
        return PF_ERR_INVALID_ARGUMENT;
    }
    std::string text;
    if (utf8_text != nullptr) {
        const jsize len = env->GetArrayLength(utf8_text);
        if (len > 0) {
            text.resize(static_cast<size_t>(len));
            env->GetByteArrayRegion(utf8_text, 0, len, reinterpret_cast<jbyte *>(text.data()));
        }
    }
    return static_cast<jint>(pf_session_send_clipboard_text(h->session, text.data(), text.size()));
}

JNIEXPORT jbyteArray JNICALL
Java_com_playfast_android_nativebridge_PlayfastNative_nativePollClipboardText(
    JNIEnv *env, jclass, jlong handle_ptr, jlong last_serial, jlongArray out_serial)
{
    auto *h = from_handle(handle_ptr);
    if (h == nullptr || h->session == nullptr) {
        return nullptr;
    }
    uint64_t serial = 0;
    size_t byte_len = 0;
    pf_result rv = pf_session_poll_clipboard_text(h->session, static_cast<uint64_t>(last_serial), &serial, nullptr, 0,
                                                  &byte_len);
    if (rv == PF_NO_FRAME || (rv != PF_ERR_OUT_OF_MEMORY && rv != PF_OK)) {
        return nullptr;
    }
    std::vector<char> buf(byte_len + 1, '\0');
    rv = pf_session_poll_clipboard_text(h->session, static_cast<uint64_t>(last_serial), &serial, buf.data(),
                                        buf.size(), &byte_len);
    if (rv != PF_OK) {
        return nullptr;
    }
    if (out_serial != nullptr && env->GetArrayLength(out_serial) >= 1) {
        const jlong s = static_cast<jlong>(serial);
        env->SetLongArrayRegion(out_serial, 0, 1, &s);
    }
    const jsize out_len = static_cast<jsize>(byte_len);
    jbyteArray out = env->NewByteArray(out_len);
    if (out != nullptr && out_len > 0) {
        env->SetByteArrayRegion(out, 0, out_len, reinterpret_cast<const jbyte *>(buf.data()));
    }
    return out;
}

JNIEXPORT jint JNICALL
Java_com_playfast_android_nativebridge_PlayfastNative_nativeSelectDisplay(
    JNIEnv *, jclass, jlong handle_ptr, jint display_index)
{
    auto *h = from_handle(handle_ptr);
    if (h == nullptr || h->session == nullptr) {
        return PF_ERR_INVALID_ARGUMENT;
    }
    return static_cast<jint>(pf_session_select_display(h->session, static_cast<uint32_t>(display_index)));
}

JNIEXPORT jint JNICALL
Java_com_playfast_android_nativebridge_PlayfastNative_nativeSelectFormat(
    JNIEnv *, jclass, jlong handle_ptr, jint codec)
{
    auto *h = from_handle(handle_ptr);
    if (h == nullptr || h->session == nullptr) {
        return PF_ERR_INVALID_ARGUMENT;
    }
    return static_cast<jint>(pf_session_select_format(h->session, static_cast<pf_codec>(codec), 0u));
}

JNIEXPORT jobjectArray JNICALL
Java_com_playfast_android_nativebridge_PlayfastNative_nativeGetDisplays(
    JNIEnv *env, jclass, jlong handle_ptr, jintArray out_active_index)
{
    auto *h = from_handle(handle_ptr);
    if (h == nullptr || h->session == nullptr) {
        return nullptr;
    }
    pf_display_info infos[PF_MAX_DISPLAYS]{};
    uint32_t count = 0;
    uint32_t active = 0;
    if (pf_session_get_displays(h->session, infos, PF_MAX_DISPLAYS, &count, &active) != PF_OK) {
        return nullptr;
    }
    if (out_active_index != nullptr && env->GetArrayLength(out_active_index) >= 1) {
        const jint act = static_cast<jint>(active);
        env->SetIntArrayRegion(out_active_index, 0, 1, &act);
    }
    const uint32_t n = std::min<uint32_t>(count, PF_MAX_DISPLAYS);
    jclass bytes_cls = env->FindClass("[B");
    if (bytes_cls == nullptr) {
        return nullptr;
    }
    jobjectArray arr = env->NewObjectArray(static_cast<jsize>(n), bytes_cls, nullptr);
    if (arr == nullptr) {
        env->DeleteLocalRef(bytes_cls);
        return nullptr;
    }
    for (uint32_t i = 0; i < n; ++i) {
        // 紧凑格式："index|width|height|primary|name"（UTF-8 字节数组，避免 NewStringUTF 处理 Emoji/补充平面字符崩溃）
        const std::string encoded = std::to_string(infos[i].index) + "|" + std::to_string(infos[i].width) + "|"
            + std::to_string(infos[i].height) + "|" + std::to_string(infos[i].primary) + "|" + infos[i].name;
        const jsize len = static_cast<jsize>(encoded.size());
        jbyteArray item = env->NewByteArray(len);
        if (item == nullptr) {
            env->DeleteLocalRef(arr);
            env->DeleteLocalRef(bytes_cls);
            return nullptr;
        }
        if (len > 0) {
            env->SetByteArrayRegion(item, 0, len, reinterpret_cast<const jbyte *>(encoded.data()));
        }
        env->SetObjectArrayElement(arr, static_cast<jsize>(i), item);
        env->DeleteLocalRef(item);
    }
    env->DeleteLocalRef(bytes_cls);
    return arr;
}

JNIEXPORT jboolean JNICALL
Java_com_playfast_android_nativebridge_PlayfastNative_nativePollCursor(
    JNIEnv *env, jclass, jlong handle_ptr, jlong last_serial, jlongArray out_meta, jbyteArray out_rgba)
{
    auto *h = from_handle(handle_ptr);
    if (h == nullptr || h->session == nullptr || out_meta == nullptr || env->GetArrayLength(out_meta) < 10) {
        return JNI_FALSE;
    }
    pf_cursor_shape cursor{};
    size_t cap = 0;
    std::vector<uint8_t> rgba;
    if (out_rgba != nullptr) {
        cap = static_cast<size_t>(env->GetArrayLength(out_rgba));
        rgba.resize(cap);
    }
    const pf_result rv = pf_session_poll_cursor(h->session, static_cast<uint64_t>(last_serial), &cursor,
                                                cap > 0 ? rgba.data() : nullptr, cap);
    if (rv == PF_NO_FRAME) {
        return JNI_FALSE;
    }
    if (rv != PF_OK && rv != PF_ERR_OUT_OF_MEMORY) {
        return JNI_FALSE;
    }
    const jlong meta[10] = {
        static_cast<jlong>(cursor.serial),
        static_cast<jlong>(cursor.visible),
        0L,
        0L,
        static_cast<jlong>(cursor.has_shape),
        static_cast<jlong>(cursor.width),
        static_cast<jlong>(cursor.height),
        static_cast<jlong>(cursor.hotspot_x),
        static_cast<jlong>(cursor.hotspot_y),
        static_cast<jlong>(cursor.relative_mode),
    };
    env->SetLongArrayRegion(out_meta, 0, 10, meta);
    if (rv == PF_OK && cursor.has_shape != 0 && cursor.width > 0 && cursor.height > 0 && out_rgba != nullptr) {
        const size_t bytes = static_cast<size_t>(cursor.width) * cursor.height * 4u;
        if (bytes <= cap) {
            env->SetByteArrayRegion(out_rgba, 0, static_cast<jsize>(bytes),
                                    reinterpret_cast<const jbyte *>(rgba.data()));
        }
    }
    return JNI_TRUE;
}

JNIEXPORT jobjectArray JNICALL
Java_com_playfast_android_nativebridge_PlayfastNative_nativeGetStats(
    JNIEnv *env, jclass, jlong handle_ptr, jlongArray out_nums)
{
    auto *h = from_handle(handle_ptr);
    if (h == nullptr || h->session == nullptr || out_nums == nullptr || env->GetArrayLength(out_nums) < 25) {
        return nullptr;
    }
    pf_session_stats st{};
    pf_session_get_stats(h->session, &st);
    const jlong nums[25] = {
        static_cast<jlong>(st.connected),
        static_cast<jlong>(st.rtt_us),
        static_cast<jlong>(st.loss_permille),
        static_cast<jlong>(st.negotiated_codec),
        static_cast<jlong>(st.connection_mode),
        static_cast<jlong>(st.target_bitrate_kbps),
        static_cast<jlong>(st.common_format_mask),
        static_cast<jlong>(st.remote_input_blocked),
        static_cast<jlong>(st.remote_input_block_reason),
        static_cast<jlong>(st.remote_input_block_remaining_ms),
        static_cast<jlong>(h->frame_width.load(std::memory_order_acquire)),
        static_cast<jlong>(h->frame_height.load(std::memory_order_acquire)),
        static_cast<jlong>(h->last_fps_x10.load(std::memory_order_acquire)),
        static_cast<jlong>(h->last_error_code.load(std::memory_order_acquire)),
        static_cast<jlong>(st.active_display_index),
        static_cast<jlong>(st.display_count),
        static_cast<jlong>(st.rx_bitrate_kbps),
        static_cast<jlong>(st.abr_disabled),
        static_cast<jlong>(st.display_modes_serial),
        static_cast<jlong>(st.remote_locked),
        static_cast<jlong>(st.remote_can_unlock),
        static_cast<jlong>(st.unlock_result_serial),
        static_cast<jlong>(st.unlock_result_status),
        static_cast<jlong>(st.privacy_screen_supported),
        static_cast<jlong>(st.privacy_screen_enabled),
    };
    env->SetLongArrayRegion(out_nums, 0, 25, nums);

    std::string err_text;
    {
        const std::lock_guard<std::mutex> lock(h->err_mutex);
        err_text = h->last_error_text;
    }
    jclass bytes_cls = env->FindClass("[B");
    if (bytes_cls == nullptr) {
        return nullptr;
    }
    jobjectArray strs = env->NewObjectArray(5, bytes_cls, nullptr);
    if (strs == nullptr) {
        env->DeleteLocalRef(bytes_cls);
        return nullptr;
    }
    const char *values[5] = {
        st.peer_device_id,
        st.peer_cert_fingerprint,
        st.peer_host_name,
        st.peer_platform,
        err_text.c_str(),
    };
    for (int i = 0; i < 5; ++i) {
        const char *val = values[i] != nullptr ? values[i] : "";
        const jsize len = static_cast<jsize>(std::strlen(val));
        jbyteArray item = env->NewByteArray(len);
        if (item == nullptr) {
            env->DeleteLocalRef(strs);
            env->DeleteLocalRef(bytes_cls);
            return nullptr;
        }
        if (len > 0) {
            env->SetByteArrayRegion(item, 0, len, reinterpret_cast<const jbyte *>(val));
        }
        env->SetObjectArrayElement(strs, i, item);
        env->DeleteLocalRef(item);
    }
    env->DeleteLocalRef(bytes_cls);
    return strs;
}

JNIEXPORT jint JNICALL
Java_com_playfast_android_nativebridge_PlayfastNative_nativeAgentSend(
    JNIEnv *env, jclass, jlong handle_ptr, jint kind, jbyteArray payload_utf8)
{
    auto *h = from_handle(handle_ptr);
    if (h == nullptr || h->session == nullptr || payload_utf8 == nullptr) {
        return PF_ERR_INVALID_ARGUMENT;
    }
    const jsize len = env->GetArrayLength(payload_utf8);
    if (len < 0 || static_cast<size_t>(len) > PF_AGENT_MAX_MESSAGE_BYTES) {
        return PF_ERR_INVALID_ARGUMENT;
    }
    std::vector<uint8_t> buf(static_cast<size_t>(len));
    if (len > 0) {
        env->GetByteArrayRegion(payload_utf8, 0, len, reinterpret_cast<jbyte *>(buf.data()));
    }
    const pf_result rv = pf_session_agent_send(h->session, static_cast<uint32_t>(kind), buf.data(), buf.size());
    if (!buf.empty()) {
        volatile uint8_t *p = buf.data();
        for (size_t i = 0; i < buf.size(); ++i) {
            p[i] = 0;
        }
    }
    return static_cast<jint>(rv);
}

JNIEXPORT jbyteArray JNICALL
Java_com_playfast_android_nativebridge_PlayfastNative_nativeAgentRecv(
    JNIEnv *env, jclass, jlong handle_ptr, jintArray out_kind)
{
    auto *h = from_handle(handle_ptr);
    if (h == nullptr || h->session == nullptr) {
        return nullptr;
    }
    std::vector<uint8_t> buf(PF_AGENT_MAX_MESSAGE_BYTES);
    uint32_t kind = 0;
    size_t out_size = 0;
    const pf_result rv = pf_session_agent_recv(h->session, &kind, buf.data(), PF_AGENT_MAX_MESSAGE_BYTES, &out_size);
    if (rv != PF_OK) {
        return nullptr;
    }
    if (out_kind != nullptr && env->GetArrayLength(out_kind) >= 1) {
        const jint k = static_cast<jint>(kind);
        env->SetIntArrayRegion(out_kind, 0, 1, &k);
    }
    jbyteArray out = env->NewByteArray(static_cast<jsize>(out_size));
    if (out != nullptr && out_size > 0) {
        env->SetByteArrayRegion(out, 0, static_cast<jsize>(out_size), reinterpret_cast<const jbyte *>(buf.data()));
    }
    if (out_size > 0) {
        volatile uint8_t *p = buf.data();
        for (size_t i = 0; i < out_size; ++i) {
            p[i] = 0;
        }
    }
    return out;
}

JNIEXPORT jint JNICALL
Java_com_playfast_android_nativebridge_PlayfastNative_nativeGetLastAgentMicPeak(
    JNIEnv *, jclass, jlong handle_ptr)
{
    auto *h = from_handle(handle_ptr);
    if (h == nullptr || h->session == nullptr) {
        return -1;
    }
    if (h->mic_in.last_samples_sent() == 0) {
        return 0;
    }
    return static_cast<jint>(h->mic_in.last_peak_abs());
}

JNIEXPORT jboolean JNICALL
Java_com_playfast_android_nativebridge_PlayfastNative_nativeSetAgentMicActive(
    JNIEnv *, jclass, jlong handle_ptr, jboolean active)
{
    auto *h = from_handle(handle_ptr);
    if (h == nullptr || h->session == nullptr) {
        return JNI_FALSE;
    }
    if (active == JNI_TRUE) {
        return h->mic_in.start(h->session) ? JNI_TRUE : JNI_FALSE;
    }
    h->mic_in.stop();
    return JNI_TRUE;
}

// ===========================================================================
// Server Account Authentication, Email Code, Session Verification & Live Device Polling
// ===========================================================================

JNIEXPORT jbyteArray JNICALL
Java_com_playfast_android_nativebridge_PlayfastNative_nativeServerAccountAuthenticate(
    JNIEnv *env, jclass,
    jbyteArray raw_server_input,
    jboolean is_register,
    jbyteArray username_or_email,
    jbyteArray password,
    jbyteArray invite_code,
    jbyteArray email_code)
{
    std::string srv = bytes_to_utf8(env, raw_server_input);
    const std::string user = bytes_to_utf8(env, username_or_email);
    std::string pwd = bytes_to_utf8(env, password);
    std::string inv = bytes_to_utf8(env, invite_code);
    std::string code = bytes_to_utf8(env, email_code);

    pf::net::ServerAccountAuthResult res = pf::net::server_account_authenticate(
        srv, is_register == JNI_TRUE, user, pwd, inv, code);

    secure_wipe(srv);
    secure_wipe(pwd);
    secure_wipe(inv);
    secure_wipe(code);

    std::string json = pf::net::server_account_auth_result_to_json(res);
    secure_wipe(res.session_token);
    secure_wipe(res.signal_token);
    secure_wipe(res.account_e2ee_key_hex);
    return utf8_to_bytes_wiped(env, json);
}

JNIEXPORT jbyteArray JNICALL
Java_com_playfast_android_nativebridge_PlayfastNative_nativeServerAccountSendEmailCode(
    JNIEnv *env, jclass,
    jbyteArray raw_server_input,
    jbyteArray email,
    jbyteArray invite_code)
{
    std::string srv = bytes_to_utf8(env, raw_server_input);
    std::string mail = bytes_to_utf8(env, email);
    std::string inv = bytes_to_utf8(env, invite_code);

    const pf::net::ServerSendCodeResult res = pf::net::server_account_send_email_code(srv, mail, inv);

    secure_wipe(srv);
    secure_wipe(mail);
    secure_wipe(inv);

    std::string json = pf::net::server_send_code_result_to_json(res);
    return utf8_to_bytes_wiped(env, json);
}

JNIEXPORT jbyteArray JNICALL
Java_com_playfast_android_nativebridge_PlayfastNative_nativeServerAccountVerifySession(
    JNIEnv *env, jclass,
    jbyteArray server_address,
    jbyteArray session_token,
    jbyteArray saved_e2ee_key_hex)
{
    const std::string addr = bytes_to_utf8(env, server_address);
    std::string sess = bytes_to_utf8(env, session_token);
    std::string e2ee = bytes_to_utf8(env, saved_e2ee_key_hex);

    pf::net::ServerAccountAuthResult res = pf::net::server_account_verify_session(addr, sess, e2ee);

    secure_wipe(sess);
    secure_wipe(e2ee);

    std::string json = pf::net::server_account_auth_result_to_json(res);
    secure_wipe(res.session_token);
    secure_wipe(res.signal_token);
    secure_wipe(res.account_e2ee_key_hex);
    return utf8_to_bytes_wiped(env, json);
}

JNIEXPORT jbyteArray JNICALL
Java_com_playfast_android_nativebridge_PlayfastNative_nativeServerAccountPollDevices(
    JNIEnv *env, jclass,
    jbyteArray server_address,
    jbyteArray session_token,
    jbyteArray account_e2ee_key_hex,
    jlong since_revision,
    jint wait_ms)
{
    const std::string addr = bytes_to_utf8(env, server_address);
    std::string sess = bytes_to_utf8(env, session_token);
    std::string e2ee = bytes_to_utf8(env, account_e2ee_key_hex);
    const uint64_t rev = since_revision >= 0 ? static_cast<uint64_t>(since_revision) : 0ull;
    const uint32_t wms = wait_ms > 0 ? static_cast<uint32_t>(wait_ms) : 0u;

    pf::net::ServerAccountDevicesPollResult res =
        pf::net::server_account_poll_devices(addr, sess, e2ee, rev, wms);

    secure_wipe(sess);
    secure_wipe(e2ee);

    std::string json = pf::net::server_account_poll_result_to_json(res);
    for (auto &d : res.devices) {
        secure_wipe(d.unsealed_owner_secret);
    }
    return utf8_to_bytes_wiped(env, json);
}

JNIEXPORT void JNICALL
Java_com_playfast_android_nativebridge_PlayfastNative_nativeServerAccountLogout(
    JNIEnv *env, jclass,
    jbyteArray server_address,
    jbyteArray session_token)
{
    const std::string addr = bytes_to_utf8(env, server_address);
    std::string sess = bytes_to_utf8(env, session_token);
    pf::net::server_account_logout(addr, sess, {});
    secure_wipe(sess);
}

JNIEXPORT jbyteArray JNICALL
Java_com_playfast_android_nativebridge_PlayfastNative_nativeServerAccountDeleteSelf(
    JNIEnv *env, jclass,
    jbyteArray server_address,
    jbyteArray session_token,
    jbyteArray username,
    jbyteArray current_password)
{
    const std::string addr = bytes_to_utf8(env, server_address);
    std::string sess = bytes_to_utf8(env, session_token);
    const std::string user = bytes_to_utf8(env, username);
    std::string pwd = bytes_to_utf8(env, current_password);

    const pf::net::ServerBasicActionResult res =
        pf::net::server_account_delete_self(addr, sess, user, pwd);

    secure_wipe(sess);
    secure_wipe(pwd);

    std::string json = pf::net::server_basic_action_result_to_json(res);
    return utf8_to_bytes_wiped(env, json);
}

JNIEXPORT jboolean JNICALL
Java_com_playfast_android_nativebridge_PlayfastNative_nativeServerAccountUnbindDevice(
    JNIEnv *env, jclass,
    jbyteArray server_address,
    jbyteArray session_token,
    jbyteArray device_id)
{
    const std::string addr = bytes_to_utf8(env, server_address);
    std::string sess = bytes_to_utf8(env, session_token);
    const std::string id = bytes_to_utf8(env, device_id);
    const bool ok = pf::net::server_account_unbind_device(addr, sess, id);
    secure_wipe(sess);
    return ok ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jbyteArray JNICALL
Java_com_playfast_android_nativebridge_PlayfastNative_nativeServerAccountProbePublicInfo(
    JNIEnv *env, jclass,
    jbyteArray raw_server_input)
{
    std::string srv = bytes_to_utf8(env, raw_server_input);
    const auto res = pf::net::server_account_probe_public_info(srv);
    secure_wipe(srv);
    std::string json = pf::net::server_public_info_result_to_json(res);
    return utf8_to_bytes_wiped(env, json);
}

} // extern "C"
