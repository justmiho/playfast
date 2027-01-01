#include "LocalAgentBridge.h"

#include <QMetaObject>
#include <QThread>

#if defined(_WIN32) && defined(PF_AGENT_UI)
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#  include <mmsystem.h>

#  include "agent_tunnel.h"
#  include "miniskydive_host_win.h"
#  include "playfast/agent.h"
#  if defined(PF_HAS_WIN_SERVICE)
#    include "service_ipc.h"
#  endif

#  include <algorithm>
#  include <chrono>
#  include <cstring>
#  include <span>
#endif

namespace {
#if defined(_WIN32) && defined(PF_AGENT_UI)
constexpr size_t kMaxQueuedAudioFrames = 16;
constexpr size_t kMaxQueuedControlFrames = 256;
constexpr int kBackoffDelaysMs[] = {500, 1200, 2500};
constexpr int kPipeConnectRetryCount = 3;
constexpr DWORD kPipeConnectWaitMs = 150;
constexpr auto kServiceUpgradeProbeInterval = std::chrono::milliseconds(2000);

void wipeVec(std::vector<uint8_t> &buf)
{
    if (!buf.empty()) {
        SecureZeroMemory(buf.data(), static_cast<SIZE_T>(buf.size()));
        buf.clear();
    }
}

void wipeByteArray(QByteArray &buf)
{
    if (!buf.isEmpty()) {
        SecureZeroMemory(buf.data(), static_cast<SIZE_T>(buf.size()));
        buf.clear();
    }
}

bool overlappedPipeReadExact(HANDLE pipe, HANDLE stopEv, HANDLE ioEv, uint8_t *buf, size_t len)
{
    size_t offset = 0;
    while (offset < len) {
        ResetEvent(ioEv);
        OVERLAPPED ov{};
        ov.hEvent = ioEv;
        DWORD got = 0;
        const DWORD chunk = static_cast<DWORD>(std::min<size_t>(len - offset, 65536));
        if (ReadFile(pipe, buf + offset, chunk, &got, &ov) != FALSE) {
            if (got == 0) return false;
            offset += got;
            continue;
        }
        const DWORD err = GetLastError();
        if (err != ERROR_IO_PENDING) {
            return false;
        }
        HANDLE waits[2] = {stopEv, ioEv};
        const DWORD w = WaitForMultipleObjects(2, waits, FALSE, INFINITE);
        if (w != WAIT_OBJECT_0 + 1) {
            CancelIoEx(pipe, &ov);
            DWORD dummy = 0;
            GetOverlappedResult(pipe, &ov, &dummy, TRUE);
            return false;
        }
        if (GetOverlappedResult(pipe, &ov, &got, FALSE) == FALSE || got == 0) {
            return false;
        }
        offset += got;
    }
    return true;
}

bool overlappedPipeWriteAll(HANDLE pipe, HANDLE stopEv, HANDLE ioEv, const uint8_t *data, size_t len, DWORD timeoutMs)
{
    size_t offset = 0;
    while (offset < len) {
        ResetEvent(ioEv);
        OVERLAPPED ov{};
        ov.hEvent = ioEv;
        DWORD written = 0;
        const DWORD chunk = static_cast<DWORD>(std::min<size_t>(len - offset, 65536));
        if (WriteFile(pipe, data + offset, chunk, &written, &ov) != FALSE) {
            if (written == 0) return false;
            offset += written;
            continue;
        }
        const DWORD err = GetLastError();
        if (err != ERROR_IO_PENDING) {
            return false;
        }
        HANDLE waits[2] = {stopEv, ioEv};
        const DWORD w = WaitForMultipleObjects(2, waits, FALSE, timeoutMs);
        if (w != WAIT_OBJECT_0 + 1) {
            CancelIoEx(pipe, &ov);
            DWORD dummy = 0;
            GetOverlappedResult(pipe, &ov, &dummy, TRUE);
            return false;
        }
        if (GetOverlappedResult(pipe, &ov, &written, FALSE) == FALSE || written == 0) {
            return false;
        }
        offset += written;
    }
    return true;
}
#endif
} // namespace

LocalAgentBridge::LocalAgentBridge(QObject *parent)
    : QObject(parent)
{
#if defined(_WIN32) && defined(PF_AGENT_UI)
    m_reconnectTimer = new QTimer(this);
    m_reconnectTimer->setSingleShot(true);
    connect(m_reconnectTimer, &QTimer::timeout, this, [this]() {
        bool shouldWake = false;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            if (m_desiredActive && !m_ioStop) {
                m_connectRequested = true;
                shouldWake = true;
            }
        }
        if (shouldWake) {
            ensureWorkerStarted();
            m_ioCv.notify_all();
        }
    });
#endif
}

LocalAgentBridge::~LocalAgentBridge()
{
    stop();
}

bool LocalAgentBridge::isAvailable() const
{
#if defined(_WIN32) && defined(PF_AGENT_UI)
    return pf::agent::locate_miniskydive_runtime().valid();
#else
    return false;
#endif
}

bool LocalAgentBridge::isRunning() const
{
#if defined(_WIN32) && defined(PF_AGENT_UI)
    return m_running.load(std::memory_order_acquire);
#else
    return false;
#endif
}

void LocalAgentBridge::setPreferServicePipe(bool prefer)
{
#if defined(_WIN32) && defined(PF_AGENT_UI)
    const bool prev = m_preferServicePipe.exchange(prefer, std::memory_order_acq_rel);
    if (prev == prefer) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_connectRequested = true;
    }
    m_ioCv.notify_all();
#else
    Q_UNUSED(prefer);
#endif
}

bool LocalAgentBridge::ensureConnected()
{
#if defined(_WIN32) && defined(PF_AGENT_UI)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_desiredActive = true;
        m_ioStop = false;
        m_connectRequested = true;
    }
    m_backoffStep.store(0, std::memory_order_release);
    if (m_reconnectTimer != nullptr && QThread::currentThread() == thread()) {
        m_reconnectTimer->stop();
    }
    ensureWorkerStarted();
    m_ioCv.notify_all();
    return true;
#else
    return false;
#endif
}

bool LocalAgentBridge::sendLine(const QByteArray &line)
{
#if defined(_WIN32) && defined(PF_AGENT_UI)
    QByteArray trimmed = line;
    while (trimmed.endsWith('\n') || trimmed.endsWith('\r')) {
        trimmed.chop(1);
    }
    if (trimmed.isEmpty()) {
        return true;
    }

    if (trimmed == "AI_MIC 1") {
        startMicrophone();
        return true;
    }
    if (trimmed == "AI_MIC 0") {
        stopMicrophone();
        return true;
    }

    uint8_t kind = 0;
    QByteArray payload;
    if (trimmed.startsWith("AI_WS ")) {
        kind = PF_AGENT_MSG_WS_JSON;
        payload = trimmed.mid(6);
    } else if (trimmed.startsWith("AI_RPC ")) {
        kind = PF_AGENT_MSG_RPC_REQUEST;
        payload = trimmed.mid(7);
    } else {
        wipeByteArray(trimmed);
        return false;
    }
    wipeByteArray(trimmed);

    const bool ok = enqueueFrame(kind, reinterpret_cast<const uint8_t *>(payload.constData()),
                                 static_cast<size_t>(payload.size()), false);
    wipeByteArray(payload);
    return ok;
#else
    Q_UNUSED(line);
    return false;
#endif
}

void LocalAgentBridge::stop()
{
#if defined(_WIN32) && defined(PF_AGENT_UI)
    if (m_reconnectTimer != nullptr && QThread::currentThread() == thread()) {
        m_reconnectTimer->stop();
    }
    m_connGen.fetch_add(1, std::memory_order_acq_rel);
    m_running.store(false, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_desiredActive = false;
        m_ioStop = true;
        m_connectRequested = false;
        wipeQueueLocked();
    }
    {
        std::lock_guard<std::mutex> cancelLock(m_cancelMutex);
        if (m_cancelStopEvent != nullptr) {
            SetEvent(static_cast<HANDLE>(m_cancelStopEvent));
        }
        if (m_cancelPipe != nullptr) {
            CancelIoEx(static_cast<HANDLE>(m_cancelPipe), nullptr);
        }
    }
    m_ioCv.notify_all();
    stopMicrophone();

    if (m_ioThread.joinable()) {
        if (m_ioThread.get_id() != std::this_thread::get_id()) {
            m_ioThread.join();
        } else {
            m_ioThread.detach();
        }
    }
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_ioStop = false;
    }
#endif
}

void LocalAgentBridge::stopMicrophone()
{
#if defined(_WIN32) && defined(PF_AGENT_UI)
    std::thread toJoin;
    {
        std::lock_guard<std::mutex> lock(m_micMutex);
        m_micRunning.store(false, std::memory_order_release);
        if (m_micStopEvent != nullptr) {
            SetEvent(static_cast<HANDLE>(m_micStopEvent));
        }
        if (m_micThread.joinable()) {
            toJoin = std::move(m_micThread);
        }
    }
    if (toJoin.joinable()) {
        toJoin.join();
    }
    {
        std::lock_guard<std::mutex> lock(m_micMutex);
        if (m_micStopEvent != nullptr) {
            CloseHandle(static_cast<HANDLE>(m_micStopEvent));
            m_micStopEvent = nullptr;
        }
    }
#endif
}

#if defined(_WIN32) && defined(PF_AGENT_UI)
void LocalAgentBridge::wipeQueueLocked()
{
    for (auto &f : m_outQueue) {
        wipeVec(f.payload);
    }
    m_outQueue.clear();
    m_queuedAudioCount = 0;
}

void LocalAgentBridge::ensureWorkerStarted()
{
    if (m_workerAlive.load(std::memory_order_acquire)) {
        return;
    }
    if (m_ioThread.joinable()) {
        m_ioThread.join();
    }
    m_workerAlive.store(true, std::memory_order_release);
    m_ioThread = std::thread([this]() { ioWorkerLoop(); });
}

bool LocalAgentBridge::enqueueFrame(uint8_t kind, const uint8_t *data, size_t len, bool isAudio)
{
    if (len > pf::agent::max_payload_bytes) {
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_ioStop || !m_desiredActive) {
            return false;
        }
        if (isAudio) {
            // Bound audio backlog so slow writes drop old voice chunks instead of stalling capture or UI.
            while (m_queuedAudioCount >= kMaxQueuedAudioFrames) {
                auto it = std::find_if(m_outQueue.begin(), m_outQueue.end(),
                                       [](const OutboundFrame &f) { return f.kind == PF_AGENT_MSG_WS_AUDIO; });
                if (it == m_outQueue.end()) {
                    break;
                }
                wipeVec(it->payload);
                m_outQueue.erase(it);
                --m_queuedAudioCount;
            }
        } else if ((m_outQueue.size() - m_queuedAudioCount) >= kMaxQueuedControlFrames) {
            return false;
        }
        OutboundFrame frame;
        frame.kind = kind;
        if (len > 0 && data != nullptr) {
            frame.payload.assign(data, data + len);
        }
        m_outQueue.push_back(std::move(frame));
        if (isAudio) {
            ++m_queuedAudioCount;
        }
        if (!m_running.load(std::memory_order_acquire)) {
            m_connectRequested = true;
        }
    }
    ensureWorkerStarted();
    m_ioCv.notify_all();
    return true;
}

void LocalAgentBridge::scheduleReconnectFromWorker()
{
    const int step = std::min(m_backoffStep.fetch_add(1, std::memory_order_acq_rel),
                              static_cast<int>(std::size(kBackoffDelaysMs)) - 1);
    const int delayMs = kBackoffDelaysMs[step];
    QMetaObject::invokeMethod(
        this,
        [this, delayMs]() {
            bool active = false;
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                active = m_desiredActive && !m_ioStop;
            }
            if (active && m_reconnectTimer != nullptr) {
                m_reconnectTimer->start(delayMs);
            }
        },
        Qt::QueuedConnection);
}

bool LocalAgentBridge::tryConnectServicePipe()
{
#if defined(PF_HAS_WIN_SERVICE)
    if (!m_preferServicePipe.load(std::memory_order_acquire)) {
        return false;
    }
    HANDLE pipe = INVALID_HANDLE_VALUE;
    for (int attempt = 0; attempt < kPipeConnectRetryCount; ++attempt) {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            if (m_ioStop || !m_desiredActive) {
                return false;
            }
        }
        if (WaitNamedPipeW(pf::svc::kLocalAgentPipeNameW, kPipeConnectWaitMs)) {
            pipe = CreateFileW(pf::svc::kLocalAgentPipeNameW, GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                               FILE_FLAG_OVERLAPPED, nullptr);
            if (pipe != INVALID_HANDLE_VALUE) {
                break;
            }
        }
        if (attempt + 1 < kPipeConnectRetryCount) {
            std::unique_lock<std::mutex> lock(m_mutex);
            m_ioCv.wait_for(lock, std::chrono::milliseconds(50), [this] { return m_ioStop || !m_desiredActive; });
        }
    }
    if (pipe == INVALID_HANDLE_VALUE) {
        return false;
    }
    HANDLE stopEv = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    HANDLE writeEv = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (stopEv == nullptr || writeEv == nullptr) {
        if (stopEv != nullptr) CloseHandle(stopEv);
        if (writeEv != nullptr) CloseHandle(writeEv);
        CloseHandle(pipe);
        return false;
    }

    const uint64_t connGen = m_connGen.fetch_add(1, std::memory_order_acq_rel) + 1;
    m_pipe = pipe;
    m_pipeStopEvent = stopEv;
    m_pipeWriteEvent = writeEv;
    {
        std::lock_guard<std::mutex> cancelLock(m_cancelMutex);
        m_cancelPipe = pipe;
        m_cancelStopEvent = stopEv;
    }
    m_backoffStep.store(0, std::memory_order_release);
    m_running.store(true, std::memory_order_release);
    m_pipeReaderThread = std::thread([this, pipe, stopEv, connGen] { pipeReaderLoop(pipe, stopEv, connGen); });
    QMetaObject::invokeMethod(
        this, [this]() { emit availabilityChanged(true); }, Qt::QueuedConnection);
    return true;
#else
    return false;
#endif
}

bool LocalAgentBridge::tryStartInproc()
{
    auto proc = std::make_unique<pf::agent::MiniSkydiveHostProcess>(
        [this](uint8_t kind, std::vector<uint8_t> payload) {
            if (kind == PF_AGENT_MSG_WS_JSON || kind == PF_AGENT_MSG_RPC_RESPONSE || kind == PF_AGENT_MSG_HOST_STATUS) {
                QByteArray data(reinterpret_cast<const char *>(payload.data()), static_cast<qsizetype>(payload.size()));
                QMetaObject::invokeMethod(
                    this, [this, kind, data]() { emit tunnelMessage(static_cast<quint32>(kind), data); },
                    Qt::QueuedConnection);
            }
        });
    proc->set_protect_playfast_self(true);
    if (!proc->is_available()) {
        return false;
    }
    m_connGen.fetch_add(1, std::memory_order_acq_rel);
    m_inproc = std::move(proc);
    m_backoffStep.store(0, std::memory_order_release);
    m_running.store(true, std::memory_order_release);
    QMetaObject::invokeMethod(
        this,
        [this]() {
            emit availabilityChanged(true);
            emit tunnelMessage(PF_AGENT_MSG_HOST_STATUS, QByteArrayLiteral("{\"available\":true}"));
        },
        Qt::QueuedConnection);
    return true;
}

void LocalAgentBridge::teardownBackendOnWorker()
{
    m_connGen.fetch_add(1, std::memory_order_acq_rel);
    m_running.store(false, std::memory_order_release);
    {
        std::lock_guard<std::mutex> cancelLock(m_cancelMutex);
        if (m_cancelStopEvent != nullptr) {
            SetEvent(static_cast<HANDLE>(m_cancelStopEvent));
        }
        if (m_cancelPipe != nullptr) {
            CancelIoEx(static_cast<HANDLE>(m_cancelPipe), nullptr);
        }
        m_cancelPipe = nullptr;
        m_cancelStopEvent = nullptr;
    }
    if (m_pipeStopEvent != nullptr) {
        SetEvent(static_cast<HANDLE>(m_pipeStopEvent));
    }
    if (m_pipe != nullptr) {
        CancelIoEx(static_cast<HANDLE>(m_pipe), nullptr);
    }
    if (m_pipeReaderThread.joinable()) {
        if (m_pipeReaderThread.get_id() != std::this_thread::get_id()) {
            m_pipeReaderThread.join();
        } else {
            m_pipeReaderThread.detach();
        }
    }
    if (m_pipe != nullptr) {
        CloseHandle(static_cast<HANDLE>(m_pipe));
        m_pipe = nullptr;
    }
    if (m_pipeStopEvent != nullptr) {
        CloseHandle(static_cast<HANDLE>(m_pipeStopEvent));
        m_pipeStopEvent = nullptr;
    }
    if (m_pipeWriteEvent != nullptr) {
        CloseHandle(static_cast<HANDLE>(m_pipeWriteEvent));
        m_pipeWriteEvent = nullptr;
    }
    if (m_inproc) {
        m_inproc->stop();
        m_inproc.reset();
    }
}

bool LocalAgentBridge::sendRawFrameOnWorker(uint8_t kind, const uint8_t *data, size_t len, uint32_t timeoutMs)
{
    if (len > pf::agent::max_payload_bytes) {
        return false;
    }
    if (m_pipe != nullptr && m_pipeStopEvent != nullptr && m_pipeWriteEvent != nullptr) {
        const uint32_t ulen = static_cast<uint32_t>(len);
        uint8_t hdr[5] = {
            kind,
            static_cast<uint8_t>((ulen >> 24) & 0xFFu),
            static_cast<uint8_t>((ulen >> 16) & 0xFFu),
            static_cast<uint8_t>((ulen >> 8) & 0xFFu),
            static_cast<uint8_t>(ulen & 0xFFu),
        };
        HANDLE p = static_cast<HANDLE>(m_pipe);
        HANDLE se = static_cast<HANDLE>(m_pipeStopEvent);
        HANDLE we = static_cast<HANDLE>(m_pipeWriteEvent);
        if (!overlappedPipeWriteAll(p, se, we, hdr, sizeof(hdr), static_cast<DWORD>(timeoutMs))) {
            return false;
        }
        if (len > 0 && !overlappedPipeWriteAll(p, se, we, data, len, static_cast<DWORD>(timeoutMs))) {
            return false;
        }
        return true;
    }
    if (m_inproc) {
        return m_inproc->send(kind, std::span<const uint8_t>(data, len));
    }
    return false;
}

void LocalAgentBridge::ioWorkerLoop()
{
    auto nextServiceProbe = std::chrono::steady_clock::now() + kServiceUpgradeProbeInterval;

    for (;;) {
        bool stopNow = false;
        bool desired = false;
        bool connectReq = false;
        bool pipeDisc = false;
        uint64_t discGen = 0;
        {
            std::unique_lock<std::mutex> lock(m_mutex);
            stopNow = m_ioStop;
            desired = m_desiredActive;
            connectReq = m_connectRequested;
            pipeDisc = m_pipeDisconnected;
            discGen = m_disconnectedGen;
            if (!stopNow && desired && m_pipe == nullptr && m_inproc == nullptr && !connectReq && !pipeDisc) {
                m_ioCv.wait(lock, [this] {
                    return m_ioStop || !m_desiredActive || m_connectRequested || m_pipeDisconnected;
                });
                stopNow = m_ioStop;
                desired = m_desiredActive;
                connectReq = m_connectRequested;
                pipeDisc = m_pipeDisconnected;
                discGen = m_disconnectedGen;
            }
            if (pipeDisc) {
                m_pipeDisconnected = false;
            }
            if (connectReq) {
                m_connectRequested = false;
            }
        }

        if (stopNow || !desired) {
            teardownBackendOnWorker();
            break;
        }

        if (pipeDisc && m_pipe != nullptr && m_connGen.load(std::memory_order_acquire) == discGen) {
            teardownBackendOnWorker();
            QMetaObject::invokeMethod(
                this,
                [this]() {
                    stopMicrophone();
                    emit availabilityChanged(false);
                    emit tunnelMessage(PF_AGENT_MSG_HOST_STATUS, QByteArrayLiteral("{\"available\":false}"));
                },
                Qt::QueuedConnection);
            scheduleReconnectFromWorker();
            continue;
        }

        const bool preferPipe = m_preferServicePipe.load(std::memory_order_acquire);
        if (m_pipe != nullptr && !preferPipe) {
            teardownBackendOnWorker();
            connectReq = true;
        }
#if defined(PF_HAS_WIN_SERVICE)
        if (m_inproc != nullptr && preferPipe && std::chrono::steady_clock::now() >= nextServiceProbe) {
            nextServiceProbe = std::chrono::steady_clock::now() + kServiceUpgradeProbeInterval;
            bool queueEmpty = false;
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                queueEmpty = m_outQueue.empty();
            }
            if (queueEmpty && WaitNamedPipeW(pf::svc::kLocalAgentPipeNameW, 1)) {
                teardownBackendOnWorker();
                connectReq = true;
            }
        }
#endif

        if (m_pipe == nullptr && m_inproc == nullptr) {
            if (!tryConnectServicePipe() && !tryStartInproc()) {
                QMetaObject::invokeMethod(
                    this,
                    [this]() {
                        emit availabilityChanged(false);
                        emit tunnelMessage(PF_AGENT_MSG_HOST_STATUS, QByteArrayLiteral("{\"available\":false}"));
                    },
                    Qt::QueuedConnection);
                scheduleReconnectFromWorker();
                continue;
            }
            nextServiceProbe = std::chrono::steady_clock::now() + kServiceUpgradeProbeInterval;
        }

        OutboundFrame frame;
        bool hasFrame = false;
        {
            std::unique_lock<std::mutex> lock(m_mutex);
            if (m_outQueue.empty() && !m_ioStop && m_desiredActive && !m_pipeDisconnected && !m_connectRequested) {
                m_ioCv.wait_for(lock, std::chrono::milliseconds(1000), [this] {
                    return m_ioStop || !m_desiredActive || !m_outQueue.empty() || m_pipeDisconnected
                        || m_connectRequested;
                });
            }
            if (!m_ioStop && m_desiredActive && !m_outQueue.empty()) {
                frame = std::move(m_outQueue.front());
                m_outQueue.pop_front();
                if (frame.kind == PF_AGENT_MSG_WS_AUDIO && m_queuedAudioCount > 0) {
                    --m_queuedAudioCount;
                }
                hasFrame = true;
            }
        }

        if (!hasFrame) {
            continue;
        }

        const uint32_t timeoutMs = (frame.kind == PF_AGENT_MSG_WS_AUDIO) ? 300u : 800u;
        const bool ok = sendRawFrameOnWorker(frame.kind, frame.payload.data(), frame.payload.size(), timeoutMs);
        wipeVec(frame.payload);
        if (!ok) {
            teardownBackendOnWorker();
            QMetaObject::invokeMethod(
                this,
                [this]() {
                    stopMicrophone();
                    emit availabilityChanged(false);
                    emit tunnelMessage(PF_AGENT_MSG_HOST_STATUS, QByteArrayLiteral("{\"available\":false}"));
                },
                Qt::QueuedConnection);
            scheduleReconnectFromWorker();
        }
    }

    teardownBackendOnWorker();
    m_workerAlive.store(false, std::memory_order_release);
}

void LocalAgentBridge::pipeReaderLoop(void *pipeHandle, void *stopEventHandle, uint64_t connGen)
{
    HANDLE pipe = static_cast<HANDLE>(pipeHandle);
    HANDLE stopEv = static_cast<HANDLE>(stopEventHandle);
    HANDLE readEv = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (readEv == nullptr) {
        if (m_connGen.load(std::memory_order_acquire) == connGen) {
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                m_pipeDisconnected = true;
                m_disconnectedGen = connGen;
            }
            m_ioCv.notify_all();
        }
        return;
    }

    uint8_t hdr[5]{};
    while (m_running.load(std::memory_order_acquire) && m_connGen.load(std::memory_order_acquire) == connGen) {
        if (!overlappedPipeReadExact(pipe, stopEv, readEv, hdr, sizeof(hdr))) {
            break;
        }
        const uint8_t kind = hdr[0];
        const uint32_t len = (static_cast<uint32_t>(hdr[1]) << 24) |
                             (static_cast<uint32_t>(hdr[2]) << 16) |
                             (static_cast<uint32_t>(hdr[3]) << 8) |
                             static_cast<uint32_t>(hdr[4]);
        if (len > pf::agent::max_payload_bytes) {
            break;
        }
        std::vector<uint8_t> payload(len);
        if (len > 0 && !overlappedPipeReadExact(pipe, stopEv, readEv, payload.data(), len)) {
            break;
        }
        if (kind == PF_AGENT_MSG_WS_JSON || kind == PF_AGENT_MSG_RPC_RESPONSE || kind == PF_AGENT_MSG_HOST_STATUS) {
            QByteArray data(reinterpret_cast<const char *>(payload.data()), static_cast<qsizetype>(payload.size()));
            QMetaObject::invokeMethod(
                this, [this, kind, data]() { emit tunnelMessage(static_cast<quint32>(kind), data); },
                Qt::QueuedConnection);
        }
    }

    CloseHandle(readEv);
    if (m_connGen.load(std::memory_order_acquire) == connGen) {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_pipeDisconnected = true;
            m_disconnectedGen = connGen;
        }
        m_ioCv.notify_all();
    }
}

void LocalAgentBridge::startMicrophone()
{
    stopMicrophone();
    std::lock_guard<std::mutex> lock(m_micMutex);
    HANDLE stopEv = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (stopEv == nullptr) {
        QMetaObject::invokeMethod(this, [this]() { emit micError(); }, Qt::QueuedConnection);
        return;
    }
    m_micStopEvent = stopEv;
    m_micRunning.store(true, std::memory_order_release);
    m_micThread = std::thread([this]() { micCaptureLoop(); });
}

void LocalAgentBridge::micCaptureLoop()
{
    HANDLE stopEv = nullptr;
    {
        std::lock_guard<std::mutex> lock(m_micMutex);
        stopEv = static_cast<HANDLE>(m_micStopEvent);
    }
    if (stopEv == nullptr) {
        return;
    }

    HANDLE waveEv = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (waveEv == nullptr) {
        m_micRunning.store(false, std::memory_order_release);
        QMetaObject::invokeMethod(this, [this]() { emit micError(); }, Qt::QueuedConnection);
        return;
    }

    // 24 kHz mono signed 16-bit PCM, 40 ms chunks = 1920 bytes (matching upstream MiniSkydive).
    WAVEFORMATEX wfx{};
    wfx.wFormatTag = WAVE_FORMAT_PCM;
    wfx.nChannels = 1;
    wfx.nSamplesPerSec = 24000;
    wfx.wBitsPerSample = 16;
    wfx.nBlockAlign = (wfx.nChannels * wfx.wBitsPerSample) / 8;
    wfx.nAvgBytesPerSec = wfx.nSamplesPerSec * wfx.nBlockAlign;

    HWAVEIN hwi = nullptr;
    if (waveInOpen(&hwi, WAVE_MAPPER, &wfx, reinterpret_cast<DWORD_PTR>(waveEv), 0, CALLBACK_EVENT) != MMSYSERR_NOERROR
        || hwi == nullptr) {
        CloseHandle(waveEv);
        m_micRunning.store(false, std::memory_order_release);
        QMetaObject::invokeMethod(this, [this]() { emit micError(); }, Qt::QueuedConnection);
        return;
    }

    constexpr size_t kBufCount = 4;
    constexpr size_t kChunkBytes = 1920;
    std::vector<std::vector<uint8_t>> storage(kBufCount, std::vector<uint8_t>(kChunkBytes));
    WAVEHDR headers[kBufCount]{};

    bool preparedOk = true;
    for (size_t i = 0; i < kBufCount; ++i) {
        headers[i].lpData = reinterpret_cast<LPSTR>(storage[i].data());
        headers[i].dwBufferLength = static_cast<DWORD>(kChunkBytes);
        if (waveInPrepareHeader(hwi, &headers[i], sizeof(WAVEHDR)) != MMSYSERR_NOERROR
            || waveInAddBuffer(hwi, &headers[i], sizeof(WAVEHDR)) != MMSYSERR_NOERROR) {
            preparedOk = false;
            break;
        }
    }

    if (!preparedOk || waveInStart(hwi) != MMSYSERR_NOERROR) {
        waveInReset(hwi);
        for (size_t i = 0; i < kBufCount; ++i) {
            if (headers[i].dwFlags & WHDR_PREPARED) {
                waveInUnprepareHeader(hwi, &headers[i], sizeof(WAVEHDR));
            }
        }
        waveInClose(hwi);
        CloseHandle(waveEv);
        m_micRunning.store(false, std::memory_order_release);
        QMetaObject::invokeMethod(this, [this]() { emit micError(); }, Qt::QueuedConnection);
        return;
    }

    HANDLE waits[2] = {stopEv, waveEv};
    while (m_micRunning.load(std::memory_order_acquire)) {
        const DWORD w = WaitForMultipleObjects(2, waits, FALSE, 200);
        if (w == WAIT_OBJECT_0) {
            break;
        }
        for (size_t i = 0; i < kBufCount; ++i) {
            if ((headers[i].dwFlags & WHDR_DONE) != 0) {
                if (headers[i].dwBytesRecorded > 0 && m_micRunning.load(std::memory_order_acquire)) {
                    enqueueFrame(PF_AGENT_MSG_WS_AUDIO, storage[i].data(),
                                 static_cast<size_t>(headers[i].dwBytesRecorded), true);
                }
                headers[i].dwBytesRecorded = 0;
                headers[i].dwFlags &= ~WHDR_DONE;
                if (m_micRunning.load(std::memory_order_acquire)) {
                    waveInAddBuffer(hwi, &headers[i], sizeof(WAVEHDR));
                }
            }
        }
    }

    waveInReset(hwi);
    for (size_t i = 0; i < kBufCount; ++i) {
        if (headers[i].dwFlags & WHDR_PREPARED) {
            waveInUnprepareHeader(hwi, &headers[i], sizeof(WAVEHDR));
        }
    }
    waveInClose(hwi);
    CloseHandle(waveEv);
    m_micRunning.store(false, std::memory_order_release);
}
#endif
