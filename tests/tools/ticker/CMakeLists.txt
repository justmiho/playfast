# playfast-ticker：制造稳定的屏幕变化，给回环测试和量延迟用。开发工具，不随产品发布。

add_library(playfast_ticker INTERFACE)
target_include_directories(playfast_ticker INTERFACE ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(playfast_ticker INTERFACE dwmapi)

add_executable(playfast-ticker main.cpp)
target_link_libraries(playfast-ticker PRIVATE playfast_ticker playfast::core)
