#pragma once

#include <QByteArray>
#include <QObject>
#include <QTimer>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace pf::agent {
class MiniSkydiveHostProcess;
}

// Local desktop MiniSkydive transport for playfast_ui (Windows):
//   - Prefers PlayfastService's restricted local Named Pipe (\\.\pipe\playfast_local_agent_v1)
//     so local MiniSkydive runs de-elevated under WTSQueryUserToken while still supporting
//     admin-window UIPI input proxy with Playfast self-protection;
//   - Seamlessly falls back to in-process MiniSkydiveHostProcess (with protect_playfast_self=true)
//     when PlayfastService is not running, and probes back to upgrade once the service starts;
//   - Runs all pipe connect, write, and reconnect work strictly on a dedicated background I/O
//     worker thread with a bounded outbound queue so the GUI thread never blocks;
//   - Provides zero-dependency Win32 waveIn 24 kHz mono PCM16 microphone capture for Live Voice.
class LocalAgentBridge : public QObject
{
    Q_OBJECT

public:
    explicit LocalAgentBridge(QObject *parent = nullptr);
    ~LocalAgentBridge() override;

    bool isAvailable() const;
    bool isRunning() const;

    void setPreferServicePipe(bool prefer);
    bool ensureConnected();
    bool sendLine(const QByteArray &line);
    void stop();
    void stopMicrophone();

signals:
    void tunnelMessage(quint32 kind, const QByteArray &jsonUtf8);
    void micError();
    void availabilityChanged(bool available);

private:
#if defined(_WIN32) && defined(PF_AGENT_UI)
    struct OutboundFrame {
        uint8_t kind = 0;
        std::vector<uint8_t> payload;
        uint64_t minConnGen = 0;
    };

    void ensureWorkerStarted();
    bool enqueueFrame(uint8_t kind, const uint8_t *data, size_t len, bool isAudio);
    void ioWorkerLoop();
    bool tryConnectServicePipe();
    bool tryStartInproc();
    void teardownBackendOnWorker();
    bool sendRawFrameOnWorker(uint8_t kind, const uint8_t *data, size_t len, uint32_t timeoutMs);
    void pipeReaderLoop(void *pipeHandle, void *stopEventHandle, uint64_t connGen);
    void scheduleReconnectFromWorker();
    void startMicrophone();
    void micCaptureLoop();
    void wipeQueueLocked();

    std::mutex m_mutex;
    std::condition_variable m_ioCv;
    std::deque<OutboundFrame> m_outQueue;
    size_t m_queuedAudioCount = 0;
    bool m_ioStop = false;
    bool m_desiredActive = false;
    bool m_connectRequested = false;
    bool m_pipeDisconnected = false;
    uint64_t m_disconnectedGen = 0;

    std::mutex m_cancelMutex;
    void *m_cancelPipe = nullptr;
    void *m_cancelStopEvent = nullptr;

    std::atomic<bool> m_preferServicePipe{false};
    std::atomic<bool> m_running{false};
    std::atomic<uint64_t> m_connGen{0};
    std::atomic<int> m_backoffStep{0};
    std::atomic<bool> m_workerAlive{false};

    // Owned exclusively by m_ioThread:
    std::unique_ptr<pf::agent::MiniSkydiveHostProcess> m_inproc;
    void *m_pipe = nullptr;
    void *m_pipeStopEvent = nullptr;
    void *m_pipeWriteEvent = nullptr;
    std::thread m_pipeReaderThread;

    std::thread m_ioThread;
    QTimer *m_reconnectTimer = nullptr;

    std::mutex m_micMutex;
    std::atomic<bool> m_micRunning{false};
    void *m_micStopEvent = nullptr;
    std::thread m_micThread;
#endif
};
