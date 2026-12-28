// playfast-ticker [--output <n>] [--seconds <n>] [--pattern ticker|stress]
//
// 在第 n 块输出（编号同 playfast-probe / pf_get_capture_output）的左上角附近开一个不停重画的小窗口。
// 不给 --seconds 就一直跑到窗口被关掉（Alt+F4，或者结束进程）。
// --pattern stress：开一个 1600x900 的大窗口，画面不停滚动、每 2 秒整张换一次（见 ticker.h）。

#include "ticker.h"

#include "playfast/core.h"

#include <chrono>
#include <cstdlib>
#include <string_view>
#include <thread>

int main(int argc, char *argv[])
{
    uint32_t output = 0;
    int seconds = 0;
    pf::ticker::Options options;
    for (int i = 1; i + 1 < argc; i += 2) {
        const std::string_view arg = argv[i];
        if (arg == "--output") {
            output = static_cast<uint32_t>(std::strtoul(argv[i + 1], nullptr, 10));
        } else if (arg == "--seconds") {
            seconds = std::atoi(argv[i + 1]);
        } else if (arg == "--pattern") {
            options.stress = std::string_view(argv[i + 1]) == "stress";
        }
    }

    // 窗口坐标按物理像素给，不让系统按缩放比例挪位置。
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    pf_output_info info{};
    if (pf_get_capture_output(output, &info) != PF_OK) {
        std::fprintf(stderr, "output %u not found\n", output);
        return 1;
    }

    std::atomic<bool> stop{false};
    std::thread timer;
    if (seconds > 0) {
        timer = std::thread([&stop, seconds] {
            std::this_thread::sleep_for(std::chrono::seconds(seconds));
            stop.store(true);
        });
    }
    pf::ticker::run(info.x + 60, info.y + 60, stop, options);
    if (timer.joinable()) {
        stop.store(true);
        timer.join();
    }
    return 0;
}
