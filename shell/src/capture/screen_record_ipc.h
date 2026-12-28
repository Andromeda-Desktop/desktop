#pragma once

#include <functional>

class IpcService;
class RenderContext;
class ScreenRecorder;
class ScreenshotService;

// `andromeda-shell msg screen-record-*`. The recorder is null without a session bus, the render context before it exists.
void registerScreenRecordIpc(
    IpcService& ipc, std::function<ScreenRecorder*()> recorder, ScreenshotService& screenshots,
    std::function<RenderContext*()> renderContext
);
