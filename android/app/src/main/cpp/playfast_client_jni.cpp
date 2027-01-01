// Platform-neutral JNI bindings for pf::client (playfast::client_common).
// Used in BOTH:
//   - Android APK (compiled into libplayfast_jni.so)
//   - Host JVM JUnit tests (compiled into playfast_client_jni.dll / .so / .dylib)
//
// Red lines:
//   - Zero <android/*> headers.
//   - All arbitrary UTF-8 strings / JSON payloads cross JNI as jbyteArray (standard UTF-8),
//     NEVER NewStringUTF / GetStringUTFChars, so 4-byte UTF-8 emojis (U+1F399 etc.) never abort CheckJNI.

#include "playfast/client_common.h"
#include "client/json_lite.h"

#include <jni.h>

#include <cstdint>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace {

using namespace pf::client;

std::string bytes_to_string(JNIEnv *env, jbyteArray arr)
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

jbyteArray string_to_bytes(JNIEnv *env, const std::string &s)
{
    const jsize len = static_cast<jsize>(s.size());
    jbyteArray out = env->NewByteArray(len);
    if (out != nullptr && len > 0) {
        env->SetByteArrayRegion(out, 0, len, reinterpret_cast<const jbyte *>(s.data()));
    }
    return out;
}

jbyteArray string_to_bytes_wiped(JNIEnv *env, std::string &s)
{
    jbyteArray out = string_to_bytes(env, s);
    secure_wipe(s);
    return out;
}

jobjectArray make_bytes_pair(JNIEnv *env, const std::string &first, const std::string &second)
{
    jclass cls = env->FindClass("[B");
    if (cls == nullptr) {
        return nullptr;
    }
    jobjectArray arr = env->NewObjectArray(2, cls, nullptr);
    if (arr == nullptr) {
        env->DeleteLocalRef(cls);
        return nullptr;
    }
    jbyteArray a = string_to_bytes(env, first);
    if (a == nullptr) {
        env->DeleteLocalRef(arr);
        env->DeleteLocalRef(cls);
        return nullptr;
    }
    jbyteArray b = string_to_bytes(env, second);
    if (b == nullptr) {
        env->DeleteLocalRef(a);
        env->DeleteLocalRef(arr);
        env->DeleteLocalRef(cls);
        return nullptr;
    }
    env->SetObjectArrayElement(arr, 0, a);
    env->SetObjectArrayElement(arr, 1, b);
    env->DeleteLocalRef(a);
    env->DeleteLocalRef(b);
    env->DeleteLocalRef(cls);
    return arr;
}

struct ReducerHolder {
    std::mutex mutex;
    AgentProtocolReducer reducer;

    explicit ReducerHolder(AgentReducerOptions opts) : reducer(std::move(opts)) {}
};

ReducerHolder *from_reducer_handle(jlong handle)
{
    return reinterpret_cast<ReducerHolder *>(static_cast<uintptr_t>(handle));
}

jbyteArray finish_step(JNIEnv *env, ReducerHolder *h, const std::vector<AgentSideEffect> &fx)
{
    const bool need_hydrate = h->reducer.consume_pending_hydrate();
    std::string env_json = h->reducer.dump_step_envelope_json(fx, need_hydrate);
    return string_to_bytes_wiped(env, env_json);
}

jbyteArray finish_state_only(JNIEnv *env, ReducerHolder *h)
{
    std::string env_json = h->reducer.dump_step_envelope_json({}, false);
    return string_to_bytes_wiped(env, env_json);
}

} // namespace

extern "C" {

// ---------------------------------------------------------------------------
// Item 2: Validation & Device History
// ---------------------------------------------------------------------------
JNIEXPORT jboolean JNICALL
Java_com_playfast_android_nativebridge_PlayfastClientNative_isValidDeviceIdInput(
    JNIEnv *env, jclass, jbyteArray raw)
{
    return is_valid_device_id_input(bytes_to_string(env, raw)) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jbyteArray JNICALL
Java_com_playfast_android_nativebridge_PlayfastClientNative_normalizeDeviceId(
    JNIEnv *env, jclass, jbyteArray raw)
{
    return string_to_bytes(env, normalize_device_id(bytes_to_string(env, raw)));
}

JNIEXPORT jbyteArray JNICALL
Java_com_playfast_android_nativebridge_PlayfastClientNative_formatDeviceId(
    JNIEnv *env, jclass, jbyteArray raw)
{
    return string_to_bytes(env, format_device_id(bytes_to_string(env, raw)));
}

JNIEXPORT jboolean JNICALL
Java_com_playfast_android_nativebridge_PlayfastClientNative_isValidAccessCode(
    JNIEnv *env, jclass, jbyteArray raw)
{
    std::string s = bytes_to_string(env, raw);
    const bool ok = is_valid_access_code(s);
    secure_wipe(s);
    return ok ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jboolean JNICALL
Java_com_playfast_android_nativebridge_PlayfastClientNative_isValidFingerprint(
    JNIEnv *env, jclass, jbyteArray raw)
{
    return is_valid_cert_fingerprint(bytes_to_string(env, raw), true) ? JNI_TRUE : JNI_FALSE;
}

// ---------------------------------------------------------------------------
// Item 4: Stream Resolution Mode & Bitrate Preferences
// ---------------------------------------------------------------------------
JNIEXPORT jbyteArray JNICALL
Java_com_playfast_android_nativebridge_PlayfastClientNative_normalizeResolutionMode(
    JNIEnv *env, jclass, jbyteArray raw)
{
    return string_to_bytes(env, normalize_resolution_mode(bytes_to_string(env, raw)));
}

JNIEXPORT jbyteArray JNICALL
Java_com_playfast_android_nativebridge_PlayfastClientNative_normalizeBitrateMode(
    JNIEnv *env, jclass, jbyteArray raw)
{
    return string_to_bytes(env, normalize_bitrate_mode(bytes_to_string(env, raw)));
}

JNIEXPORT jint JNICALL
Java_com_playfast_android_nativebridge_PlayfastClientNative_clampStreamBitrateKbps(
    JNIEnv *, jclass, jint bitrate_kbps)
{
    const uint32_t raw = bitrate_kbps > 0 ? static_cast<uint32_t>(bitrate_kbps) : 0u;
    return static_cast<jint>(clamp_stream_bitrate_kbps(raw));
}

JNIEXPORT jintArray JNICALL
Java_com_playfast_android_nativebridge_PlayfastClientNative_computeEffectiveViewSize(
    JNIEnv *env, jclass, jbyteArray mode_bytes, jint viewport_w, jint viewport_h, jint remote_phys_w,
    jint remote_phys_h)
{
    const StreamViewTarget target = compute_effective_view_size(
        bytes_to_string(env, mode_bytes),
        viewport_w > 0 ? static_cast<uint32_t>(viewport_w) : 0u,
        viewport_h > 0 ? static_cast<uint32_t>(viewport_h) : 0u,
        remote_phys_w > 0 ? static_cast<uint32_t>(remote_phys_w) : 0u,
        remote_phys_h > 0 ? static_cast<uint32_t>(remote_phys_h) : 0u);
    jintArray out = env->NewIntArray(2);
    if (out == nullptr) {
        return nullptr;
    }
    const jint vals[2] = {static_cast<jint>(target.width), static_cast<jint>(target.height)};
    env->SetIntArrayRegion(out, 0, 2, vals);
    return out;
}

JNIEXPORT jbyteArray JNICALL
Java_com_playfast_android_nativebridge_PlayfastClientNative_normalizePlatform(
    JNIEnv *env, jclass, jbyteArray raw, jbyteArray fallback)
{
    return string_to_bytes(env, normalize_platform(bytes_to_string(env, raw), bytes_to_string(env, fallback)));
}

JNIEXPORT jobjectArray JNICALL
Java_com_playfast_android_nativebridge_PlayfastClientNative_splitServerKeyAndAddress(
    JNIEnv *env, jclass, jbyteArray raw)
{
    std::string input = bytes_to_string(env, raw);
    auto [key, addr] = split_server_key_and_address(input);
    secure_wipe(input);
    jobjectArray out = make_bytes_pair(env, key, addr);
    secure_wipe(key);
    return out;
}

JNIEXPORT jboolean JNICALL
Java_com_playfast_android_nativebridge_PlayfastClientNative_isValidServerKey(
    JNIEnv *env, jclass, jbyteArray raw)
{
    std::string key = bytes_to_string(env, raw);
    const bool ok = is_valid_server_key(key);
    secure_wipe(key);
    return ok ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jbyteArray JNICALL
Java_com_playfast_android_nativebridge_PlayfastClientNative_deviceHistoryUpsertJson(
    JNIEnv *env, jclass, jbyteArray list_json, jbyteArray device_id, jbyteArray host_name, jbyteArray platform,
    jbyteArray cert_fingerprint, jbyteArray encrypted_access_code, jlong now_ms, jint preferred_codec,
    jbyteArray direct_address)
{
    DeviceHistoryStore store;
    store.from_json(bytes_to_string(env, list_json), "windows");
    SavedDeviceRecord rec;
    rec.device_id = bytes_to_string(env, device_id);
    rec.host_name = bytes_to_string(env, host_name);
    rec.platform = bytes_to_string(env, platform);
    rec.cert_fingerprint = bytes_to_string(env, cert_fingerprint);
    rec.encrypted_access_code = bytes_to_string(env, encrypted_access_code);
    rec.last_connected_epoch_ms = static_cast<int64_t>(now_ms);
    rec.preferred_codec = codec_id_to_name(static_cast<int>(preferred_codec));
    rec.last_direct_address = bytes_to_string(env, direct_address);
    store.upsert_confirmed(rec, true);
    return string_to_bytes(env, store.to_json("windows"));
}

JNIEXPORT jboolean JNICALL
Java_com_playfast_android_nativebridge_PlayfastClientNative_isValidUnlockSecret(
    JNIEnv *env, jclass, jbyteArray raw)
{
    std::string s = bytes_to_string(env, raw);
    const bool ok = is_valid_unlock_secret(s);
    secure_wipe(s);
    return ok ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jbyteArray JNICALL
Java_com_playfast_android_nativebridge_PlayfastClientNative_normalizeUnlockKind(
    JNIEnv *env, jclass, jbyteArray raw)
{
    return string_to_bytes(env, normalize_unlock_kind(bytes_to_string(env, raw)));
}

JNIEXPORT jbyteArray JNICALL
Java_com_playfast_android_nativebridge_PlayfastClientNative_deviceHistorySetUnlockJson(
    JNIEnv *env, jclass, jbyteArray list_json, jbyteArray device_id, jbyteArray encrypted_unlock_secret,
    jbyteArray unlock_kind, jboolean auto_unlock)
{
    DeviceHistoryStore store;
    store.from_json(bytes_to_string(env, list_json), "windows");
    store.set_unlock_credential(bytes_to_string(env, device_id), bytes_to_string(env, encrypted_unlock_secret),
                                bytes_to_string(env, unlock_kind), auto_unlock == JNI_TRUE);
    return string_to_bytes(env, store.to_json("windows"));
}

JNIEXPORT jbyteArray JNICALL
Java_com_playfast_android_nativebridge_PlayfastClientNative_deviceHistoryClearUnlockJson(
    JNIEnv *env, jclass, jbyteArray list_json, jbyteArray device_id)
{
    DeviceHistoryStore store;
    store.from_json(bytes_to_string(env, list_json), "windows");
    store.clear_unlock_credential(bytes_to_string(env, device_id));
    return string_to_bytes(env, store.to_json("windows"));
}

JNIEXPORT jbyteArray JNICALL
Java_com_playfast_android_nativebridge_PlayfastClientNative_deviceHistoryInvalidateCodeJson(
    JNIEnv *env, jclass, jbyteArray list_json, jbyteArray device_id)
{
    DeviceHistoryStore store;
    store.from_json(bytes_to_string(env, list_json), "windows");
    store.clear_credential(bytes_to_string(env, device_id));
    return string_to_bytes(env, store.to_json("windows"));
}

JNIEXPORT jbyteArray JNICALL
Java_com_playfast_android_nativebridge_PlayfastClientNative_deviceHistoryRemoveJson(
    JNIEnv *env, jclass, jbyteArray list_json, jbyteArray device_id)
{
    DeviceHistoryStore store;
    store.from_json(bytes_to_string(env, list_json), "windows");
    store.remove(bytes_to_string(env, device_id));
    return string_to_bytes(env, store.to_json("windows"));
}

JNIEXPORT jbyteArray JNICALL
Java_com_playfast_android_nativebridge_PlayfastClientNative_deviceHistoryNormalizeJson(
    JNIEnv *env, jclass, jbyteArray list_json)
{
    DeviceHistoryStore store;
    store.from_json(bytes_to_string(env, list_json), "windows");
    return string_to_bytes(env, store.to_json("windows"));
}

// ---------------------------------------------------------------------------
// Item 3: Update URLs, SemVer, manifest.json & SHA-256
// ---------------------------------------------------------------------------
JNIEXPORT jbyteArray JNICALL
Java_com_playfast_android_nativebridge_PlayfastClientNative_normalizeBaseUrl(
    JNIEnv *env, jclass, jbyteArray raw)
{
    return string_to_bytes(env, normalize_base_url(bytes_to_string(env, raw)));
}

JNIEXPORT jbyteArray JNICALL
Java_com_playfast_android_nativebridge_PlayfastClientNative_resolveUpdateBaseUrl(
    JNIEnv *env, jclass, jbyteArray source_id, jbyteArray custom_url)
{
    return string_to_bytes(env, resolve_update_base_url(bytes_to_string(env, source_id), bytes_to_string(env, custom_url)));
}

JNIEXPORT jbyteArray JNICALL
Java_com_playfast_android_nativebridge_PlayfastClientNative_joinUpdateUrl(
    JNIEnv *env, jclass, jbyteArray base_url, jbyteArray rel_or_abs)
{
    return string_to_bytes(env, join_update_url(bytes_to_string(env, base_url), bytes_to_string(env, rel_or_abs)));
}

JNIEXPORT jboolean JNICALL
Java_com_playfast_android_nativebridge_PlayfastClientNative_isValidSha256Hex(
    JNIEnv *env, jclass, jbyteArray raw)
{
    return is_valid_sha256_hex(bytes_to_string(env, raw)) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jbyteArray JNICALL
Java_com_playfast_android_nativebridge_PlayfastClientNative_sanitizeApkFileName(
    JNIEnv *env, jclass, jbyteArray raw)
{
    return string_to_bytes(env, sanitize_package_file_name(bytes_to_string(env, raw), ".apk"));
}

JNIEXPORT jint JNICALL
Java_com_playfast_android_nativebridge_PlayfastClientNative_compareVersions(
    JNIEnv *env, jclass, jbyteArray lhs, jbyteArray rhs)
{
    return static_cast<jint>(compare_versions(bytes_to_string(env, lhs), bytes_to_string(env, rhs)));
}

JNIEXPORT jbyteArray JNICALL
Java_com_playfast_android_nativebridge_PlayfastClientNative_checkAndroidManifestJson(
    JNIEnv *env, jclass, jbyteArray manifest_json, jbyteArray base_url, jbyteArray current_version)
{
    const ManifestUpdateResult res = check_manifest_update(
        bytes_to_string(env, manifest_json), bytes_to_string(env, base_url), bytes_to_string(env, current_version),
        "android-arm64", "android", ".apk", "Android");
    return string_to_bytes(env, dump_manifest_update_result_json(res));
}

JNIEXPORT jbyteArray JNICALL
Java_com_playfast_android_nativebridge_PlayfastClientNative_sha256FileHex(
    JNIEnv *env, jclass, jbyteArray utf8_path)
{
    std::string hex;
    std::string err;
    if (!sha256_file_hex(bytes_to_string(env, utf8_path), hex, err)) {
        return nullptr;
    }
    return string_to_bytes(env, hex);
}

JNIEXPORT jboolean JNICALL
Java_com_playfast_android_nativebridge_PlayfastClientNative_shouldSweepCachedApk(
    JNIEnv *env, jclass, jbyteArray file_name, jbyteArray current_version)
{
    return should_sweep_cached_apk(bytes_to_string(env, file_name), bytes_to_string(env, current_version)) ? JNI_TRUE
                                                                                                             : JNI_FALSE;
}

// ---------------------------------------------------------------------------
// Item 1: Agent Settings & Protocol Reducer
// ---------------------------------------------------------------------------
JNIEXPORT jint JNICALL
Java_com_playfast_android_nativebridge_PlayfastClientNative_clampContextMaxTokens(
    JNIEnv *, jclass, jint tokens)
{
    return static_cast<jint>(clamp_context_max_tokens(static_cast<int>(tokens)));
}

JNIEXPORT jbyteArray JNICALL
Java_com_playfast_android_nativebridge_PlayfastClientNative_cleanAsciiField(
    JNIEnv *env, jclass, jbyteArray raw)
{
    std::string s = bytes_to_string(env, raw);
    std::string cleaned = clean_ascii_field(s);
    secure_wipe(s);
    return string_to_bytes_wiped(env, cleaned);
}

JNIEXPORT jbyteArray JNICALL
Java_com_playfast_android_nativebridge_PlayfastClientNative_normalizeDialect(
    JNIEnv *env, jclass, jbyteArray raw)
{
    return string_to_bytes(env, normalize_dialect(bytes_to_string(env, raw)));
}

JNIEXPORT jbyteArray JNICALL
Java_com_playfast_android_nativebridge_PlayfastClientNative_normalizeThinkingFormat(
    JNIEnv *env, jclass, jbyteArray raw)
{
    return string_to_bytes(env, normalize_thinking_format(bytes_to_string(env, raw)));
}

JNIEXPORT jbyteArray JNICALL
Java_com_playfast_android_nativebridge_PlayfastClientNative_normalizeFastReasoningEffort(
    JNIEnv *env, jclass, jbyteArray raw)
{
    return string_to_bytes(env, normalize_fast_reasoning_effort(bytes_to_string(env, raw)));
}

JNIEXPORT jbyteArray JNICALL
Java_com_playfast_android_nativebridge_PlayfastClientNative_normalizeSlowReasoningEffort(
    JNIEnv *env, jclass, jbyteArray raw)
{
    return string_to_bytes(env, normalize_slow_reasoning_effort(bytes_to_string(env, raw)));
}

JNIEXPORT jbyteArray JNICALL
Java_com_playfast_android_nativebridge_PlayfastClientNative_inferModelThinkingProfileJson(
    JNIEnv *env, jclass, jbyteArray model, jbyteArray dialect, jbyteArray thinking_format, jbyteArray base_url)
{
    return string_to_bytes(env, infer_model_thinking_profile_json(bytes_to_string(env, model),
                                                                  bytes_to_string(env, dialect),
                                                                  bytes_to_string(env, thinking_format),
                                                                  bytes_to_string(env, base_url)));
}

JNIEXPORT jbyteArray JNICALL
Java_com_playfast_android_nativebridge_PlayfastClientNative_buildOpenAiModelsUrl(
    JNIEnv *env, jclass, jbyteArray base_url)
{
    return string_to_bytes(env, build_openai_models_url(bytes_to_string(env, base_url)));
}

JNIEXPORT jbyteArray JNICALL
Java_com_playfast_android_nativebridge_PlayfastClientNative_parseOpenAiModelsResponseJson(
    JNIEnv *env, jclass, jbyteArray body_utf8)
{
    return string_to_bytes(env, parse_openai_models_response_json(bytes_to_string(env, body_utf8)));
}

JNIEXPORT jboolean JNICALL
Java_com_playfast_android_nativebridge_PlayfastClientNative_isInsecurePublicCleartextEndpoint(
    JNIEnv *env, jclass, jbyteArray endpoint_url, jboolean has_api_key)
{
    const bool insecure =
        is_insecure_public_cleartext_endpoint(bytes_to_string(env, endpoint_url), has_api_key == JNI_TRUE);
    return insecure ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jbyteArray JNICALL
Java_com_playfast_android_nativebridge_PlayfastClientNative_normalizeAgentSettingsJson(
    JNIEnv *env, jclass, jbyteArray input_json_utf8)
{
    return string_to_bytes(env, normalize_agent_settings_envelope_json(bytes_to_string(env, input_json_utf8)));
}

JNIEXPORT jbyteArray JNICALL
Java_com_playfast_android_nativebridge_PlayfastClientNative_normalizeAsrMode(
    JNIEnv *env, jclass, jbyteArray raw)
{
    return string_to_bytes(env, normalize_asr_mode(bytes_to_string(env, raw)));
}

JNIEXPORT jbyteArray JNICALL
Java_com_playfast_android_nativebridge_PlayfastClientNative_normalizeAsrProfile(
    JNIEnv *env, jclass, jbyteArray raw)
{
    return string_to_bytes(env, normalize_asr_profile(bytes_to_string(env, raw)));
}

JNIEXPORT jobjectArray JNICALL
Java_com_playfast_android_nativebridge_PlayfastClientNative_selectDialectPresets(
    JNIEnv *env, jclass, jbyteArray current_url, jbyteArray current_model, jbyteArray next_dialect)
{
    auto [url, model] = select_dialect_presets(
        bytes_to_string(env, current_url), bytes_to_string(env, current_model), bytes_to_string(env, next_dialect));
    return make_bytes_pair(env, url, model);
}

JNIEXPORT jbyteArray JNICALL
Java_com_playfast_android_nativebridge_PlayfastClientNative_snapEffortToProfile(
    JNIEnv *env, jclass, jbyteArray effort, jboolean supports_thinking, jbyteArray min_enabled_effort,
    jbyteArray supported_efforts_json, jboolean is_slow_slot)
{
    AgentModelThinkingProfile prof;
    prof.supports_thinking = (supports_thinking == JNI_TRUE);
    prof.min_enabled_effort = bytes_to_string(env, min_enabled_effort);
    if (prof.min_enabled_effort.empty()) {
        prof.min_enabled_effort = "low";
    }
    if (auto parsed = pf::json::parse(bytes_to_string(env, supported_efforts_json)); parsed && parsed->is_array()) {
        for (const auto &el : parsed->as_array()) {
            if (el.is_string()) {
                prof.supported_efforts.push_back(el.as_string());
            }
        }
    }
    std::string snapped = snap_effort_to_profile(bytes_to_string(env, effort), prof, is_slow_slot == JNI_TRUE);
    return string_to_bytes(env, snapped);
}

JNIEXPORT jbyteArray JNICALL
Java_com_playfast_android_nativebridge_PlayfastClientNative_buildRemoteConfigPayloadV4Json(
    JNIEnv *env, jclass, jbyteArray dialect, jbyteArray url, jbyteArray model, jbyteArray channels_json,
    jbyteArray fast_provider_id, jbyteArray fast_model, jbyteArray fast_reasoning_effort, jbyteArray slow_mode,
    jbyteArray slow_provider_id, jbyteArray slow_model, jbyteArray slow_reasoning_effort, jboolean playbook_enabled,
    jbyteArray plain_fast_api_key, jbyteArray plain_slow_api_key, jbyteArray asr_mode, jbyteArray asr_profile,
    jbyteArray asr_endpoint, jbyteArray asr_model, jbyteArray plain_asr_api_key, jint capture_max_edge,
    jint capture_jpeg_quality, jbyteArray device_target, jbyteArray display_target, jboolean virtual_cursor,
    jboolean route_replies_to_captions, jboolean tts_enabled, jint max_steps_per_task, jint context_max_tokens,
    jint click_hover_ms, jint click_hold_ms, jboolean remote_esc_stop, jboolean include_secrets)
{
    AgentSettingsData cfg;
    cfg.dialect = bytes_to_string(env, dialect);
    cfg.url = bytes_to_string(env, url);
    cfg.model = bytes_to_string(env, model);
    cfg.channels = agent_channels_from_json(bytes_to_string(env, channels_json));
    cfg.fast_provider_id = bytes_to_string(env, fast_provider_id);
    cfg.fast_model = bytes_to_string(env, fast_model);
    cfg.fast_reasoning_effort = bytes_to_string(env, fast_reasoning_effort);
    cfg.slow_mode = bytes_to_string(env, slow_mode);
    cfg.slow_provider_id = bytes_to_string(env, slow_provider_id);
    cfg.slow_model = bytes_to_string(env, slow_model);
    cfg.slow_reasoning_effort = bytes_to_string(env, slow_reasoning_effort);
    cfg.playbook_enabled = (playbook_enabled == JNI_TRUE);
    cfg.asr_mode = bytes_to_string(env, asr_mode);
    cfg.asr_profile = bytes_to_string(env, asr_profile);
    cfg.asr_endpoint = bytes_to_string(env, asr_endpoint);
    cfg.asr_model = bytes_to_string(env, asr_model);
    cfg.capture_max_edge = static_cast<int>(capture_max_edge);
    cfg.capture_jpeg_quality = static_cast<int>(capture_jpeg_quality);
    cfg.device_target = bytes_to_string(env, device_target);
    cfg.display_target = bytes_to_string(env, display_target);
    cfg.virtual_cursor = (virtual_cursor == JNI_TRUE);
    cfg.route_replies_to_captions = (route_replies_to_captions == JNI_TRUE);
    cfg.tts_enabled = (tts_enabled == JNI_TRUE);
    cfg.max_steps_per_task = static_cast<int>(max_steps_per_task);
    cfg.context_max_tokens = static_cast<int>(context_max_tokens);
    cfg.click_hover_ms = static_cast<int>(click_hover_ms);
    cfg.click_hold_ms = static_cast<int>(click_hold_ms);
    cfg.remote_esc_stop = (remote_esc_stop == JNI_TRUE);

    std::string fast_key = bytes_to_string(env, plain_fast_api_key);
    std::string slow_key = bytes_to_string(env, plain_slow_api_key);
    std::string asr_key = bytes_to_string(env, plain_asr_api_key);
    std::string json =
        build_remote_config_payload_json(cfg, fast_key, slow_key, asr_key, include_secrets == JNI_TRUE);
    secure_wipe(fast_key);
    secure_wipe(slow_key);
    secure_wipe(asr_key);
    return string_to_bytes_wiped(env, json);
}

JNIEXPORT jbyteArray JNICALL
Java_com_playfast_android_nativebridge_PlayfastClientNative_sanitizeModelDisplayText(
    JNIEnv *env, jclass, jbyteArray raw)
{
    return string_to_bytes(env, sanitize_model_display_text(bytes_to_string(env, raw)));
}

JNIEXPORT jbyteArray JNICALL
Java_com_playfast_android_nativebridge_PlayfastClientNative_inkColorHex(
    JNIEnv *env, jclass, jbyteArray raw)
{
    return string_to_bytes(env, ink_color_hex(bytes_to_string(env, raw)));
}

JNIEXPORT jlong JNICALL
Java_com_playfast_android_nativebridge_PlayfastClientNative_agentReducerCreate(
    JNIEnv *, jclass, jint msg_ws_json, jint msg_rpc_request, jint msg_rpc_response, jint msg_host_status)
{
    AgentReducerOptions opts;
    opts.msg_ws_json = static_cast<uint32_t>(msg_ws_json);
    opts.msg_rpc_request = static_cast<uint32_t>(msg_rpc_request);
    opts.msg_rpc_response = static_cast<uint32_t>(msg_rpc_response);
    opts.msg_host_status = static_cast<uint32_t>(msg_host_status);
    opts.require_local_config = true;
    opts.hydrate_on_bar_visible = false;
    opts.initial_bar_visible = true;
    auto *h = new ReducerHolder(std::move(opts));
    return static_cast<jlong>(reinterpret_cast<uintptr_t>(h));
}

JNIEXPORT void JNICALL
Java_com_playfast_android_nativebridge_PlayfastClientNative_agentReducerDestroy(
    JNIEnv *, jclass, jlong handle)
{
    delete from_reducer_handle(handle);
}

JNIEXPORT jbyteArray JNICALL
Java_com_playfast_android_nativebridge_PlayfastClientNative_agentReducerUpdateSettingsMeta(
    JNIEnv *env, jclass, jlong handle, jboolean is_configured, jboolean virtual_cursor,
    jboolean route_replies_to_captions, jboolean tts_enabled, jbyteArray display_target)
{
    auto *h = from_reducer_handle(handle);
    if (h == nullptr) return nullptr;
    std::lock_guard<std::mutex> lock(h->mutex);
    h->reducer.update_settings_meta(is_configured == JNI_TRUE, virtual_cursor == JNI_TRUE,
                                    route_replies_to_captions == JNI_TRUE, tts_enabled == JNI_TRUE,
                                    bytes_to_string(env, display_target));
    return finish_state_only(env, h);
}

JNIEXPORT jbyteArray JNICALL
Java_com_playfast_android_nativebridge_PlayfastClientNative_agentReducerOnTunnelMessage(
    JNIEnv *env, jclass, jlong handle, jint kind, jbyteArray json_utf8, jlong now_ms)
{
    auto *h = from_reducer_handle(handle);
    if (h == nullptr) return nullptr;
    std::lock_guard<std::mutex> lock(h->mutex);
    auto fx = h->reducer.on_tunnel_message(static_cast<uint32_t>(kind), bytes_to_string(env, json_utf8),
                                           static_cast<int64_t>(now_ms));
    return finish_step(env, h, fx);
}

JNIEXPORT jbyteArray JNICALL
Java_com_playfast_android_nativebridge_PlayfastClientNative_agentReducerFulfillHydrate(
    JNIEnv *env, jclass, jlong handle, jbyteArray cfg_payload_json, jbyteArray device_target)
{
    auto *h = from_reducer_handle(handle);
    if (h == nullptr) return nullptr;
    std::lock_guard<std::mutex> lock(h->mutex);
    std::string cfg = bytes_to_string(env, cfg_payload_json);
    auto fx = h->reducer.fulfill_hydrate(std::move(cfg), bytes_to_string(env, device_target));
    return finish_step(env, h, fx);
}

JNIEXPORT jbyteArray JNICALL
Java_com_playfast_android_nativebridge_PlayfastClientNative_agentReducerOnToolbarAiClicked(
    JNIEnv *env, jclass, jlong handle)
{
    auto *h = from_reducer_handle(handle);
    if (h == nullptr) return nullptr;
    std::lock_guard<std::mutex> lock(h->mutex);
    return finish_step(env, h, h->reducer.on_toolbar_ai_clicked());
}

JNIEXPORT jbyteArray JNICALL
Java_com_playfast_android_nativebridge_PlayfastClientNative_agentReducerSetBarVisible(
    JNIEnv *env, jclass, jlong handle, jboolean visible)
{
    auto *h = from_reducer_handle(handle);
    if (h == nullptr) return nullptr;
    std::lock_guard<std::mutex> lock(h->mutex);
    return finish_step(env, h, h->reducer.set_bar_visible(visible == JNI_TRUE));
}

JNIEXPORT jbyteArray JNICALL
Java_com_playfast_android_nativebridge_PlayfastClientNative_agentReducerSetBarExpanded(
    JNIEnv *env, jclass, jlong handle, jboolean expanded)
{
    auto *h = from_reducer_handle(handle);
    if (h == nullptr) return nullptr;
    std::lock_guard<std::mutex> lock(h->mutex);
    return finish_step(env, h, h->reducer.set_bar_expanded(expanded == JNI_TRUE));
}

JNIEXPORT jbyteArray JNICALL
Java_com_playfast_android_nativebridge_PlayfastClientNative_agentReducerToggleDrawer(
    JNIEnv *env, jclass, jlong handle, jbyteArray drawer)
{
    auto *h = from_reducer_handle(handle);
    if (h == nullptr) return nullptr;
    std::lock_guard<std::mutex> lock(h->mutex);
    h->reducer.toggle_drawer(bytes_to_string(env, drawer));
    return finish_state_only(env, h);
}

JNIEXPORT jbyteArray JNICALL
Java_com_playfast_android_nativebridge_PlayfastClientNative_agentReducerSyncUpdatedConfig(
    JNIEnv *env, jclass, jlong handle)
{
    auto *h = from_reducer_handle(handle);
    if (h == nullptr) return nullptr;
    std::lock_guard<std::mutex> lock(h->mutex);
    return finish_step(env, h, h->reducer.sync_updated_config());
}

JNIEXPORT jbyteArray JNICALL
Java_com_playfast_android_nativebridge_PlayfastClientNative_agentReducerPushPartialConfig(
    JNIEnv *env, jclass, jlong handle, jbyteArray patch_json)
{
    auto *h = from_reducer_handle(handle);
    if (h == nullptr) return nullptr;
    std::lock_guard<std::mutex> lock(h->mutex);
    return finish_step(env, h, h->reducer.push_partial_config(bytes_to_string(env, patch_json)));
}

JNIEXPORT jbyteArray JNICALL
Java_com_playfast_android_nativebridge_PlayfastClientNative_agentReducerSetLive(
    JNIEnv *env, jclass, jlong handle, jboolean on, jlong now_ms)
{
    auto *h = from_reducer_handle(handle);
    if (h == nullptr) return nullptr;
    std::lock_guard<std::mutex> lock(h->mutex);
    return finish_step(env, h, h->reducer.set_live(on == JNI_TRUE, static_cast<int64_t>(now_ms)));
}

JNIEXPORT jbyteArray JNICALL
Java_com_playfast_android_nativebridge_PlayfastClientNative_agentReducerStartPushToTalk(
    JNIEnv *env, jclass, jlong handle, jlong now_ms)
{
    auto *h = from_reducer_handle(handle);
    if (h == nullptr) return nullptr;
    std::lock_guard<std::mutex> lock(h->mutex);
    return finish_step(env, h, h->reducer.start_push_to_talk(static_cast<int64_t>(now_ms)));
}

JNIEXPORT jbyteArray JNICALL
Java_com_playfast_android_nativebridge_PlayfastClientNative_agentReducerFinishPushToTalk(
    JNIEnv *env, jclass, jlong handle, jlong now_ms, jboolean cancelled)
{
    auto *h = from_reducer_handle(handle);
    if (h == nullptr) return nullptr;
    std::lock_guard<std::mutex> lock(h->mutex);
    return finish_step(env, h, h->reducer.finish_push_to_talk(static_cast<int64_t>(now_ms), cancelled == JNI_TRUE));
}

JNIEXPORT jbyteArray JNICALL
Java_com_playfast_android_nativebridge_PlayfastClientNative_agentReducerOnMicSilenceDetected(
    JNIEnv *env, jclass, jlong handle, jlong now_ms)
{
    auto *h = from_reducer_handle(handle);
    if (h == nullptr) return nullptr;
    std::lock_guard<std::mutex> lock(h->mutex);
    return finish_step(env, h, h->reducer.on_mic_silence_detected(static_cast<int64_t>(now_ms)));
}

JNIEXPORT jbyteArray JNICALL
Java_com_playfast_android_nativebridge_PlayfastClientNative_agentReducerOnMicError(
    JNIEnv *env, jclass, jlong handle, jlong now_ms)
{
    auto *h = from_reducer_handle(handle);
    if (h == nullptr) return nullptr;
    std::lock_guard<std::mutex> lock(h->mutex);
    return finish_step(env, h, h->reducer.on_mic_error(static_cast<int64_t>(now_ms)));
}

JNIEXPORT jbyteArray JNICALL
Java_com_playfast_android_nativebridge_PlayfastClientNative_agentReducerSendText(
    JNIEnv *env, jclass, jlong handle, jbyteArray text, jlong now_ms)
{
    auto *h = from_reducer_handle(handle);
    if (h == nullptr) return nullptr;
    std::lock_guard<std::mutex> lock(h->mutex);
    return finish_step(env, h, h->reducer.send_text(bytes_to_string(env, text), static_cast<int64_t>(now_ms)));
}

JNIEXPORT jbyteArray JNICALL
Java_com_playfast_android_nativebridge_PlayfastClientNative_agentReducerSetGoal(
    JNIEnv *env, jclass, jlong handle, jbyteArray text, jboolean start_now, jlong now_ms)
{
    auto *h = from_reducer_handle(handle);
    if (h == nullptr) return nullptr;
    std::lock_guard<std::mutex> lock(h->mutex);
    return finish_step(
        env, h, h->reducer.set_goal(bytes_to_string(env, text), start_now == JNI_TRUE, static_cast<int64_t>(now_ms)));
}

JNIEXPORT jbyteArray JNICALL
Java_com_playfast_android_nativebridge_PlayfastClientNative_agentReducerPauseGoal(
    JNIEnv *env, jclass, jlong handle)
{
    auto *h = from_reducer_handle(handle);
    if (h == nullptr) return nullptr;
    std::lock_guard<std::mutex> lock(h->mutex);
    return finish_step(env, h, h->reducer.pause_goal());
}

JNIEXPORT jbyteArray JNICALL
Java_com_playfast_android_nativebridge_PlayfastClientNative_agentReducerResumeGoal(
    JNIEnv *env, jclass, jlong handle, jlong now_ms)
{
    auto *h = from_reducer_handle(handle);
    if (h == nullptr) return nullptr;
    std::lock_guard<std::mutex> lock(h->mutex);
    return finish_step(env, h, h->reducer.resume_goal(static_cast<int64_t>(now_ms)));
}

JNIEXPORT jbyteArray JNICALL
Java_com_playfast_android_nativebridge_PlayfastClientNative_agentReducerToggleGoalRunning(
    JNIEnv *env, jclass, jlong handle, jlong now_ms)
{
    auto *h = from_reducer_handle(handle);
    if (h == nullptr) return nullptr;
    std::lock_guard<std::mutex> lock(h->mutex);
    return finish_step(env, h, h->reducer.toggle_goal_running(static_cast<int64_t>(now_ms)));
}

JNIEXPORT jbyteArray JNICALL
Java_com_playfast_android_nativebridge_PlayfastClientNative_agentReducerClearGoal(
    JNIEnv *env, jclass, jlong handle)
{
    auto *h = from_reducer_handle(handle);
    if (h == nullptr) return nullptr;
    std::lock_guard<std::mutex> lock(h->mutex);
    return finish_step(env, h, h->reducer.clear_goal());
}

JNIEXPORT jbyteArray JNICALL
Java_com_playfast_android_nativebridge_PlayfastClientNative_agentReducerRerunTask(
    JNIEnv *env, jclass, jlong handle, jbyteArray title, jlong now_ms)
{
    auto *h = from_reducer_handle(handle);
    if (h == nullptr) return nullptr;
    std::lock_guard<std::mutex> lock(h->mutex);
    return finish_step(env, h, h->reducer.rerun_task(bytes_to_string(env, title), static_cast<int64_t>(now_ms)));
}

JNIEXPORT jbyteArray JNICALL
Java_com_playfast_android_nativebridge_PlayfastClientNative_agentReducerClearCompletedTasks(
    JNIEnv *env, jclass, jlong handle)
{
    auto *h = from_reducer_handle(handle);
    if (h == nullptr) return nullptr;
    std::lock_guard<std::mutex> lock(h->mutex);
    h->reducer.clear_completed_tasks();
    return finish_state_only(env, h);
}

JNIEXPORT jbyteArray JNICALL
Java_com_playfast_android_nativebridge_PlayfastClientNative_agentReducerClearReply(
    JNIEnv *env, jclass, jlong handle)
{
    auto *h = from_reducer_handle(handle);
    if (h == nullptr) return nullptr;
    std::lock_guard<std::mutex> lock(h->mutex);
    h->reducer.clear_reply();
    return finish_state_only(env, h);
}

JNIEXPORT jbyteArray JNICALL
Java_com_playfast_android_nativebridge_PlayfastClientNative_agentReducerClearInk(
    JNIEnv *env, jclass, jlong handle)
{
    auto *h = from_reducer_handle(handle);
    if (h == nullptr) return nullptr;
    std::lock_guard<std::mutex> lock(h->mutex);
    h->reducer.clear_ink();
    return finish_state_only(env, h);
}

JNIEXPORT jbyteArray JNICALL
Java_com_playfast_android_nativebridge_PlayfastClientNative_agentReducerOnTtsSpeakingChanged(
    JNIEnv *env, jclass, jlong handle, jboolean speaking)
{
    auto *h = from_reducer_handle(handle);
    if (h == nullptr) return nullptr;
    std::lock_guard<std::mutex> lock(h->mutex);
    return finish_step(env, h, h->reducer.on_tts_speaking_changed(speaking == JNI_TRUE));
}

JNIEXPORT jbyteArray JNICALL
Java_com_playfast_android_nativebridge_PlayfastClientNative_agentReducerStopTask(
    JNIEnv *env, jclass, jlong handle, jboolean pause_live, jlong now_ms)
{
    auto *h = from_reducer_handle(handle);
    if (h == nullptr) return nullptr;
    std::lock_guard<std::mutex> lock(h->mutex);
    return finish_step(env, h, h->reducer.stop_task(pause_live == JNI_TRUE, static_cast<int64_t>(now_ms)));
}

JNIEXPORT jbyteArray JNICALL
Java_com_playfast_android_nativebridge_PlayfastClientNative_agentReducerTickExpiry(
    JNIEnv *env, jclass, jlong handle, jlong now_ms)
{
    auto *h = from_reducer_handle(handle);
    if (h == nullptr) return nullptr;
    std::lock_guard<std::mutex> lock(h->mutex);
    if (!h->reducer.tick_expiry(static_cast<int64_t>(now_ms))) {
        return nullptr;
    }
    return finish_state_only(env, h);
}

JNIEXPORT jbyteArray JNICALL
Java_com_playfast_android_nativebridge_PlayfastClientNative_agentReducerReset(
    JNIEnv *env, jclass, jlong handle)
{
    auto *h = from_reducer_handle(handle);
    if (h == nullptr) return nullptr;
    std::lock_guard<std::mutex> lock(h->mutex);
    h->reducer.reset(true);
    return finish_state_only(env, h);
}

JNIEXPORT jbyteArray JNICALL
Java_com_playfast_android_nativebridge_PlayfastClientNative_agentReducerUndoPlaybookEntry(
    JNIEnv *env, jclass, jlong handle, jbyteArray entry_id)
{
    auto *h = from_reducer_handle(handle);
    if (h == nullptr) return nullptr;
    std::lock_guard<std::mutex> lock(h->mutex);
    return finish_step(env, h, h->reducer.undo_playbook_entry(bytes_to_string(env, entry_id)));
}

JNIEXPORT jbyteArray JNICALL
Java_com_playfast_android_nativebridge_PlayfastClientNative_agentReducerClearPlaybook(
    JNIEnv *env, jclass, jlong handle)
{
    auto *h = from_reducer_handle(handle);
    if (h == nullptr) return nullptr;
    std::lock_guard<std::mutex> lock(h->mutex);
    return finish_step(env, h, h->reducer.clear_playbook());
}

JNIEXPORT jbyteArray JNICALL
Java_com_playfast_android_nativebridge_PlayfastClientNative_agentReducerDismissPlaybookToast(
    JNIEnv *env, jclass, jlong handle)
{
    auto *h = from_reducer_handle(handle);
    if (h == nullptr) return nullptr;
    std::lock_guard<std::mutex> lock(h->mutex);
    h->reducer.dismiss_playbook_toast();
    return finish_state_only(env, h);
}

JNIEXPORT jbyteArray JNICALL
Java_com_playfast_android_nativebridge_PlayfastClientNative_agentReducerGetStateJson(
    JNIEnv *env, jclass, jlong handle)
{
    auto *h = from_reducer_handle(handle);
    if (h == nullptr) return nullptr;
    std::lock_guard<std::mutex> lock(h->mutex);
    return string_to_bytes(env, h->reducer.dump_state_json());
}

// ===========================================================================
// Item 5: Session failure classification & user-facing reason formatting
// ===========================================================================

JNIEXPORT jbyteArray JNICALL
Java_com_playfast_android_nativebridge_PlayfastClientNative_classifySessionFailureJson(
    JNIEnv *env, jclass,
    jint error_code,
    jbyteArray raw_detail,
    jboolean direct_ip,
    jboolean authenticated,
    jboolean path_switching,
    jboolean switching_to_relay)
{
    pf::client::SessionFailureContext ctx{};
    ctx.error_code = static_cast<int>(error_code);
    ctx.raw_detail = bytes_to_string(env, raw_detail);
    ctx.direct_ip = (direct_ip == JNI_TRUE);
    ctx.authenticated = (authenticated == JNI_TRUE);
    ctx.path_switching = (path_switching == JNI_TRUE);
    ctx.switching_to_relay = (switching_to_relay == JNI_TRUE);
    const pf::client::SessionFailureInfo info = pf::client::classify_session_failure(ctx);
    return string_to_bytes(env, pf::client::dump_session_failure_json(info));
}

JNIEXPORT jboolean JNICALL
Java_com_playfast_android_nativebridge_PlayfastClientNative_deviceMatchesQuery(
    JNIEnv *env, jclass, jbyteArray device_id, jbyteArray host_name, jbyteArray query)
{
    return pf::client::device_matches_query(
               bytes_to_string(env, device_id),
               bytes_to_string(env, host_name),
               bytes_to_string(env, query))
        ? JNI_TRUE
        : JNI_FALSE;
}

JNIEXPORT jbyteArray JNICALL
Java_com_playfast_android_nativebridge_PlayfastClientNative_formatInputBlockMessage(
    JNIEnv *env, jclass, jboolean blocked, jint reason, jint remaining_ms)
{
    const uint32_t r = reason > 0 ? static_cast<uint32_t>(reason) : 0u;
    const uint32_t rem = remaining_ms > 0 ? static_cast<uint32_t>(remaining_ms) : 0u;
    return string_to_bytes(env, pf::client::format_input_block_message(blocked == JNI_TRUE, r, rem));
}

JNIEXPORT jbyteArray JNICALL
Java_com_playfast_android_nativebridge_PlayfastClientNative_computeRelayStatus(
    JNIEnv *env, jclass, jboolean has_server_config, jboolean signaling_online, jboolean timed_out)
{
    return string_to_bytes(
        env,
        pf::client::compute_relay_status(
            has_server_config == JNI_TRUE,
            signaling_online == JNI_TRUE,
            timed_out == JNI_TRUE));
}

JNIEXPORT jbyteArray JNICALL
Java_com_playfast_android_nativebridge_PlayfastClientNative_computeConnectionStage(
    JNIEnv *env, jclass, jboolean has_active_session, jboolean authenticated, jboolean frame_ready)
{
    return string_to_bytes(
        env,
        pf::client::compute_connection_stage(
            has_active_session == JNI_TRUE,
            authenticated == JNI_TRUE,
            frame_ready == JNI_TRUE));
}

// ===========================================================================
// Item 6: Server account login/register input validation & invite bundle parser
// ===========================================================================

JNIEXPORT jbyteArray JNICALL
Java_com_playfast_android_nativebridge_PlayfastClientNative_parseServerBundleInputJson(
    JNIEnv *env, jclass, jbyteArray raw_input, jint default_port)
{
    std::string raw = bytes_to_string(env, raw_input);
    const uint16_t def_port = (default_port > 0 && default_port <= 65535)
        ? static_cast<uint16_t>(default_port)
        : static_cast<uint16_t>(443);
    const pf::client::ParsedServerBundle parsed = pf::client::parse_server_bundle_input(raw, def_port);
    secure_wipe(raw);
    std::string json = pf::client::dump_parsed_server_bundle_json(parsed);
    return string_to_bytes_wiped(env, json);
}

JNIEXPORT jbyteArray JNICALL
Java_com_playfast_android_nativebridge_PlayfastClientNative_validateAccountEmail(
    JNIEnv *env, jclass, jbyteArray raw_email)
{
    const std::string raw = bytes_to_string(env, raw_email);
    std::string canonical;
    if (!pf::client::is_valid_account_email_input(raw, canonical)) {
        return string_to_bytes(env, {});
    }
    return string_to_bytes(env, canonical);
}

JNIEXPORT jbyteArray JNICALL
Java_com_playfast_android_nativebridge_PlayfastClientNative_validateAccountUsername(
    JNIEnv *env, jclass, jbyteArray raw_username)
{
    const std::string raw = bytes_to_string(env, raw_username);
    std::string canonical;
    if (!pf::client::is_valid_account_username_input(raw, canonical)) {
        return string_to_bytes(env, {});
    }
    return string_to_bytes(env, canonical);
}

JNIEXPORT jboolean JNICALL
Java_com_playfast_android_nativebridge_PlayfastClientNative_isValidAccountPassword(
    JNIEnv *env, jclass, jbyteArray raw_password)
{
    std::string pwd = bytes_to_string(env, raw_password);
    const bool ok = pf::client::is_valid_account_password_input(pwd);
    secure_wipe(pwd);
    return ok ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jbyteArray JNICALL
Java_com_playfast_android_nativebridge_PlayfastClientNative_validateEmailVerificationCode(
    JNIEnv *env, jclass, jbyteArray raw_code)
{
    const std::string raw = bytes_to_string(env, raw_code);
    std::string code6;
    if (!pf::client::is_valid_email_verification_code_input(raw, code6)) {
        return string_to_bytes(env, {});
    }
    return string_to_bytes(env, code6);
}

JNIEXPORT jbyteArray JNICALL
Java_com_playfast_android_nativebridge_PlayfastClientNative_buildServerWebPortalUrl(
    JNIEnv *env, jclass, jbyteArray raw_input, jint default_port)
{
    std::string raw = bytes_to_string(env, raw_input);
    const uint16_t def_port = (default_port > 0 && default_port <= 65535)
        ? static_cast<uint16_t>(default_port)
        : static_cast<uint16_t>(443);
    std::string url = pf::client::build_server_web_portal_url(raw, def_port);
    secure_wipe(raw);
    return string_to_bytes(env, url);
}

} // extern "C"
