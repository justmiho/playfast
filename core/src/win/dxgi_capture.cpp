#include "dxgi_capture.h"

#include "../log.h"
#include "desktop_util.h"

namespace pf::win {

std::unique_ptr<DxgiCapture> DxgiCapture::create(ComPtr<ID3D11Device> device, const DesktopOutput &output,
                                                 std::string &error, bool follow_input_desktop)
{
    std::unique_ptr<DxgiCapture> capture(new DxgiCapture());
    capture->device_ = std::move(device);
    capture->output_ = output.output;
    capture->follow_input_desktop_ = follow_input_desktop;

    const RECT &rect = output.output_desc.DesktopCoordinates;
    capture->output_rect_ = rect;
    capture->width_ = static_cast<uint32_t>(rect.right > rect.left ? (rect.right - rect.left) : 1);
    capture->height_ = static_cast<uint32_t>(rect.bottom > rect.top ? (rect.bottom - rect.top) : 1);
    capture->format_ = DXGI_FORMAT_B8G8R8A8_UNORM;
    capture->first_frame_ = true;

    const HRESULT hr = capture->open();
    if (FAILED(hr)) {
        // 启动时若正处于 Windows 锁屏界面、登录界面、UAC 安全桌面或远程会话断开状态，
        // DuplicateOutput 会返回瞬态 E_ACCESSDENIED / ACCESS_LOST / SESSION_DISCONNECTED；
        // 保留从输出坐标取得的初始尺寸并继续初始化，后续 acquire() 会在桌面恢复可访问时自动重建 duplication。
        if (hr == E_ACCESSDENIED || hr == DXGI_ERROR_ACCESS_LOST || hr == DXGI_ERROR_SESSION_DISCONNECTED
            || hr == DXGI_ERROR_MODE_CHANGE_IN_PROGRESS || hr == DXGI_ERROR_NOT_CURRENTLY_AVAILABLE) {
            pf::log(PF_LOG_WARNING,
                    "dxgi capture: desktop temporarily inaccessible at startup (%s); will retry when desktop is active",
                    hresult_string(hr).c_str());
            return capture;
        }
        error = "DuplicateOutput failed: " + hresult_string(hr);
        return nullptr;
    }
    return capture;
}

HRESULT DxgiCapture::open()
{
    duplication_.Reset();
    output_name_.clear();
    frame_held_ = false;

    if (follow_input_desktop_) {
        std::string desktop_name;
        if (sync_thread_to_input_desktop(&desktop_name)) {
            pf::log(PF_LOG_INFO, "dxgi capture: switched thread to input desktop '%s'", desktop_name.c_str());
        }
    }

    const HRESULT hr = output_->DuplicateOutput(device_.Get(), &duplication_);
    if (FAILED(hr)) {
        if (hr == E_ACCESSDENIED || hr == DXGI_ERROR_SESSION_DISCONNECTED) {
            desktop_inaccessible_ = true;
        }
        return hr;
    }
    desktop_inaccessible_ = false;

    DXGI_OUTDUPL_DESC desc{};
    duplication_->GetDesc(&desc);
    width_ = desc.ModeDesc.Width;
    height_ = desc.ModeDesc.Height;
    format_ = desc.ModeDesc.Format;
    DXGI_OUTPUT_DESC output_desc{};
    if (SUCCEEDED(output_->GetDesc(&output_desc))) {
        output_rect_ = output_desc.DesktopCoordinates;
        if (output_desc.AttachedToDesktop) output_name_ = narrow(output_desc.DeviceName);
    }
    first_frame_ = true;
    dxgi_has_visible_ = false;
    dxgi_visible_ = true;
    last_os_cursor_poll_us_ = 0;
    return S_OK;
}

void DxgiCapture::release_frame()
{
    if (frame_held_ && duplication_) {
        duplication_->ReleaseFrame();
    }
    frame_held_ = false;
}

void DxgiCapture::restart()
{
    release_frame();
    duplication_.Reset();
    first_frame_ = true;
    dxgi_has_visible_ = false;
    dxgi_visible_ = true;
    last_os_cursor_poll_us_ = 0;
}

bool DxgiCapture::poll_cursor_state()
{
    return refresh_cursor_state(true);
}

bool DxgiCapture::export_cached_shape(net::NormalizedCursor &out) const
{
    if (!shape_cache_.has_shape || dxgi_shape_transparent_ || shape_cache_.width == 0 || shape_cache_.height == 0
        || shape_cache_.rgba.empty()) {
        return false;
    }
    out = shape_cache_;
    out.visible = true;
    out.relative_mode = false;
    return true;
}

void DxgiCapture::seed_shape_cache(const net::NormalizedCursor &shape)
{
    if (!shape.has_shape || shape.width == 0 || shape.height == 0 || shape.rgba.empty()
        || net::is_cursor_fully_transparent(shape)) {
        return;
    }
    shape_cache_ = shape;
    dxgi_shape_transparent_ = false;
}

bool DxgiCapture::extract_pointer(const DXGI_OUTDUPL_FRAME_INFO &info)
{
    if (info.LastMouseUpdateTime.QuadPart == 0 && info.PointerShapeBufferSize == 0) {
        return false;
    }

    if (info.LastMouseUpdateTime.QuadPart != 0) {
        dxgi_has_visible_ = true;
        dxgi_visible_ = info.PointerPosition.Visible != FALSE;
    }

    if (info.PointerShapeBufferSize > 0) {
        UINT buf_size = info.PointerShapeBufferSize;
        if (pointer_shape_buf_.size() < buf_size) {
            pointer_shape_buf_.resize(buf_size);
        }
        UINT required = 0;
        DXGI_OUTDUPL_POINTER_SHAPE_INFO shape_info{};
        HRESULT hr = duplication_->GetFramePointerShape(buf_size, pointer_shape_buf_.data(), &required, &shape_info);
        if (hr == DXGI_ERROR_MORE_DATA && required > 0) {
            pointer_shape_buf_.resize(required);
            buf_size = required;
            hr = duplication_->GetFramePointerShape(buf_size, pointer_shape_buf_.data(), &required, &shape_info);
        }
        if (SUCCEEDED(hr) && required > 0) {
            net::NormalizedCursor normalized;
            bool ok = false;
            const uint32_t hot_x = shape_info.HotSpot.x > 0 ? static_cast<uint32_t>(shape_info.HotSpot.x) : 0u;
            const uint32_t hot_y = shape_info.HotSpot.y > 0 ? static_cast<uint32_t>(shape_info.HotSpot.y) : 0u;
            switch (shape_info.Type) {
            case DXGI_OUTDUPL_POINTER_SHAPE_TYPE_COLOR:
                ok = net::normalize_color_cursor(shape_info.Width, shape_info.Height, shape_info.Pitch, hot_x, hot_y,
                                                 pointer_shape_buf_.data(), required, normalized);
                break;
            case DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MONOCHROME:
                ok = net::normalize_monochrome_cursor(shape_info.Width, shape_info.Height, shape_info.Pitch, hot_x,
                                                      hot_y, pointer_shape_buf_.data(), required, normalized);
                break;
            case DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MASKED_COLOR:
                ok = net::normalize_masked_color_cursor(shape_info.Width, shape_info.Height, shape_info.Pitch, hot_x,
                                                        hot_y, pointer_shape_buf_.data(), required, normalized);
                break;
            default:
                break;
            }
            if (ok) {
                dxgi_shape_transparent_ = net::is_cursor_fully_transparent(normalized);
                shape_cache_ = std::move(normalized);
            }
        }
    }

    return true;
}

bool DxgiCapture::refresh_cursor_state(bool force_os_poll)
{
    constexpr int64_t kOsCursorPollIntervalUs = 10000; // 10 ms
    const int64_t now = now_us();
    if (force_os_poll || !os_cursor_known_ || (now - last_os_cursor_poll_us_) >= kOsCursorPollIntervalUs) {
        last_os_cursor_poll_us_ = now;
        const bool mouse_present = (GetSystemMetrics(SM_MOUSEPRESENT) != 0);
        CURSORINFO ci{};
        ci.cbSize = sizeof(ci);
        if (!mouse_present) {
            // 无物理鼠标接入的设备（如无头主机/虚拟显示器）Windows 会常驻报告 CURSOR_SHOWING == 0，
            // 不能误判为游戏隐藏光标，否则会导致控制端鼠标被永久隐藏和锁死。
            os_cursor_known_ = true;
            os_cursor_showing_ = true;
            os_cursor_hcursor_null_ = false;
            os_cursor_in_output_ = true;
            os_cursor_pos_ = {
                output_rect_.left + (output_rect_.right - output_rect_.left) / 2,
                output_rect_.top + (output_rect_.bottom - output_rect_.top) / 2,
            };
        } else if (GetCursorInfo(&ci) != FALSE) {
            const bool prev_known = os_cursor_known_;
            const bool prev_showing = os_cursor_showing_;
            os_cursor_known_ = true;
            os_cursor_pos_ = ci.ptScreenPos;
            os_cursor_in_output_ = (PtInRect(&output_rect_, ci.ptScreenPos) != FALSE);

            // 同时检查 CURSOR_SHOWING（ShowCursor(FALSE)）与 hCursor != NULL（Unreal/PUBG 常用 SetCursor(NULL)）。
            // 注意：
            //   1. 普通用户态下若鼠标悬停于管理员或 UIAccess 窗口上方，UIPI 会将 ci.hCursor 屏蔽为 NULL；
            //   2. 多显示器切换后，若系统光标仍停留在旧显示器上（!os_cursor_in_output_），新显示器的 DXGI
            //      必然报告 PointerPosition.Visible = FALSE，绝不能把旧屏幕上的 hCursor == NULL（如打字隐藏指针、
            //      跨屏 UIPI/UIAccess 窗口等）当作新屏幕主动隐藏光标，否则会触发相对鼠标死锁。
            bool cursor_showing = (ci.flags & CURSOR_SHOWING) != 0;
            bool hcursor_null = false;
            if (cursor_showing && ci.hCursor == nullptr && os_cursor_in_output_) {
                const HWND under = WindowFromPoint(ci.ptScreenPos);
                const bool uipi_masked = (under != nullptr && is_window_elevated_above_self(under))
                    || is_foreground_uipi_blocked();
                if (!uipi_masked && !(dxgi_has_visible_ && dxgi_visible_)) {
                    hcursor_null = true;
                }
            }
            os_cursor_hcursor_null_ = hcursor_null;
            os_cursor_showing_ = cursor_showing && !hcursor_null;
            // 当应用/游戏刚恢复显示系统光标（例如 PUBG 按 Tab/Esc/M 打开背包或菜单），
            // 立刻清除可能滞后 1 帧的旧 DXGI 隐藏标记，避免退出相对模式延迟。
            if (prev_known && !prev_showing && os_cursor_showing_) {
                dxgi_has_visible_ = false;
                dxgi_visible_ = true;
            }
        }
    }

    const bool cursor_on_this_output = !os_cursor_known_ || os_cursor_in_output_;

    bool clip_active_on_output = false;
    bool clipped_small = false;
    if (os_cursor_known_ && os_cursor_in_output_) {
        RECT clip{};
        if (GetClipCursor(&clip) != FALSE) {
            const LONG cw = clip.right - clip.left;
            const LONG ch = clip.bottom - clip.top;
            if (cw > 0 && ch > 0) {
                const POINT clip_center{clip.left + cw / 2, clip.top + ch / 2};
                const bool clip_in_output = (PtInRect(&output_rect_, clip_center) != FALSE);
                if (clip_in_output && cw <= 64 && ch <= 64 && os_cursor_showing_ && dxgi_has_visible_
                    && !dxgi_visible_) {
                    clipped_small = true;
                }
                const RECT virt = query_virtual_desktop_rect();
                const bool smaller_than_virtual = (clip.left > virt.left || clip.top > virt.top
                                                   || clip.right < virt.right || clip.bottom < virt.bottom);
                if (clip_in_output && smaller_than_virtual) {
                    clip_active_on_output = true;
                }
            }
        }
    }

    const bool os_hidden = os_cursor_known_ && os_cursor_in_output_ && !os_cursor_showing_;
    const bool blank_shape = shape_cache_.has_shape && dxgi_shape_transparent_ && cursor_on_this_output;
    const bool cursor_hidden_on_output = os_hidden || blank_shape || clipped_small;

    bool fg_fullscreen_on_output = false;
    if (cursor_hidden_on_output && os_cursor_known_ && os_cursor_in_output_ && !clip_active_on_output
        && !clipped_small) {
        const HWND fg = GetForegroundWindow();
        if (fg != nullptr && IsWindowVisible(fg) != FALSE && IsIconic(fg) == FALSE && !is_shell_desktop_window(fg)
            && !is_window_elevated_above_self(fg)) {
            RECT fg_rc{};
            if (GetWindowRect(fg, &fg_rc) != FALSE && fg_rc.left <= output_rect_.left && fg_rc.top <= output_rect_.top
                && fg_rc.right >= output_rect_.right && fg_rc.bottom >= output_rect_.bottom) {
                const HWND under = WindowFromPoint(os_cursor_pos_);
                const HWND under_root = under != nullptr ? GetAncestor(under, GA_ROOT) : nullptr;
                if (under_root == nullptr || under_root == fg) {
                    fg_fullscreen_on_output = true;
                }
            }
        }
    }

    // 仅当系统光标位于当前被采集显示器内，且本屏应用不仅隐藏了光标还通过 ClipCursor 约束了鼠标范围
    // （或本屏正处于非桌面的全屏前台窗口内）时，才启用 FPS/3D 相对鼠标模式。
    const bool effective_relative = os_cursor_known_ && os_cursor_in_output_ && cursor_hidden_on_output
        && (clip_active_on_output || clipped_small || fg_fullscreen_on_output);

    // 多显示器下系统光标暂处于另一块屏幕（!os_cursor_in_output_），或普通窗口仅因打字隐藏了指针（hCursor == NULL）时，
    // 控制端正在操作当前屏幕，必须保持控制端光标可见，绝不能因本屏 DXGI PointerPosition.Visible = FALSE 而丢失鼠标。
    bool effective_visible = true;
    if (effective_relative) {
        effective_visible = false;
    } else if (os_cursor_known_ && os_cursor_in_output_) {
        const bool explicitly_hidden = (!os_cursor_showing_ && !os_cursor_hcursor_null_) || blank_shape;
        if (explicitly_hidden) {
            effective_visible = false;
        }
    }

    const bool want_shape = effective_visible && shape_cache_.has_shape && !dxgi_shape_transparent_;
    const uint64_t want_hash = want_shape ? shape_cache_.shape_hash : 0ull;
    const uint64_t cur_hash = cursor_.has_shape ? cursor_.shape_hash : 0ull;
    if (has_cursor_ && cursor_.visible == effective_visible && cursor_.relative_mode == effective_relative
        && cursor_.has_shape == want_shape && cur_hash == want_hash) {
        return false;
    }

    if (want_shape) {
        cursor_ = shape_cache_;
        cursor_.visible = true;
        cursor_.relative_mode = false;
    } else {
        cursor_ = {};
        cursor_.visible = effective_visible;
        cursor_.relative_mode = effective_relative;
        cursor_.has_shape = false;
    }
    has_cursor_ = true;
    return true;
}

DxgiCapture::Status DxgiCapture::acquire(uint32_t timeout_ms, CapturedFrame &frame)
{
    frame = {};
    release_frame();

    if (!duplication_) {
        // 上次失效后还没重建成功。切到安全桌面（UAC、锁屏）期间会一直 E_ACCESSDENIED，
        // 普通权限的进程抓不到那个桌面，只能等它切回来。
        const HRESULT hr = open();
        if (FAILED(hr)) {
            if (hr == E_ACCESSDENIED || hr == DXGI_ERROR_ACCESS_LOST || hr == DXGI_ERROR_SESSION_DISCONNECTED
                || hr == DXGI_ERROR_MODE_CHANGE_IN_PROGRESS || hr == DXGI_ERROR_NOT_CURRENTLY_AVAILABLE) {
                Sleep(timeout_ms < 50 ? timeout_ms : 50);
                return Status::timeout;
            }
            last_error_ = "DuplicateOutput failed: " + hresult_string(hr);
            return Status::error;
        }
    }

    DXGI_OUTDUPL_FRAME_INFO info{};
    ComPtr<IDXGIResource> resource;
    bool any_cursor_changed = false;
    for (int attempt = 0;; ++attempt) {
        info = {};
        resource.Reset();
        const HRESULT hr = duplication_->AcquireNextFrame(timeout_ms, &info, &resource);
        if (hr == DXGI_ERROR_WAIT_TIMEOUT) {
            if (refresh_cursor_state(true)) {
                any_cursor_changed = true;
            }
            if (any_cursor_changed) {
                frame.cursor_changed = true;
                return Status::cursor_only;
            }
            return Status::timeout;
        }
        if (hr == DXGI_ERROR_ACCESS_LOST || hr == DXGI_ERROR_INVALID_CALL) {
            duplication_.Reset(); // 下次进来时重建
            output_name_.clear();
            if (refresh_cursor_state(true)) {
                any_cursor_changed = true;
            }
            if (any_cursor_changed) {
                frame.cursor_changed = true;
                return Status::cursor_only;
            }
            return Status::timeout;
        }
        if (FAILED(hr)) {
            last_error_ = "AcquireNextFrame failed: " + hresult_string(hr);
            return Status::error;
        }
        frame_held_ = true;

        // 必须在 ReleaseFrame() 之前抽取指针形状与可见性，并结合系统 GetCursorInfo 判定隐藏/相对模式。
        const bool pointer_event = extract_pointer(info);
        if (refresh_cursor_state(pointer_event || first_frame_)) {
            any_cursor_changed = true;
        }

        // LastPresentTime 为 0 表示桌面图像没更新，这次只是鼠标位置或形状变了。
        if (info.LastPresentTime.QuadPart != 0) {
            break;
        }
        // duplication 刚建好时要小心（2026-11-27 实测）：马上去取，先拿到的是一个
        // LastPresentTime = 0、AccumulatedFrames = 0 的帧，它的图像是空的（全黑）；真正的完整桌面
        // 紧跟在后面。所以空帧不能当第一帧收下，否则发出去的第一个关键帧是一张黑图，
        // 屏幕静止时对面就一直看着它。这里放掉它、马上再取一次，把紧跟着的那一帧拿到手。
        const bool empty = info.AccumulatedFrames == 0;
        if (first_frame_ && !empty) {
            break;
        }
        release_frame();
        if (!first_frame_ || attempt != 0) {
            if (any_cursor_changed) {
                frame.cursor_changed = true;
                return Status::cursor_only;
            }
            return Status::timeout;
        }
    }
    first_frame_ = false;

    if (FAILED(resource.As(&frame.texture))) {
        release_frame();
        last_error_ = "desktop image is not an ID3D11Texture2D";
        return Status::error;
    }
    frame.present_time_us = info.LastPresentTime.QuadPart != 0 ? qpc_to_us(info.LastPresentTime.QuadPart) : now_us();
    frame.accumulated_frames = info.AccumulatedFrames;
    frame.cursor_changed = any_cursor_changed;
    return Status::frame;
}

} // namespace pf::win
