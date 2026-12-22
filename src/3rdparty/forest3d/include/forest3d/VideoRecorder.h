#pragma once

// =============================================================================
// forest3d — Direct ffmpeg MP4 Video Recorder
// =============================================================================

#include <cstdint>
#include <cstdio>
#include <string>

namespace forest3d {

class VideoRecorder {
public:
    VideoRecorder() = default;
    ~VideoRecorder();

    VideoRecorder(const VideoRecorder&) = delete;
    VideoRecorder& operator=(const VideoRecorder&) = delete;

    // Spawn ffmpeg reading raw RGBA frames from stdin and writing H.264 MP4.
    bool start(const std::string& outputPath,
               int width,
               int height,
               int fps = 30,
               int crf = 18,
               std::string* outError = nullptr);

    // Write one RGBA8 frame (bottom-up OpenGL glReadPixels layout; ffmpeg applies vflip).
    bool writeFrame(const uint8_t* rgbaBottomUp, int width, int height);

    // Close pipe and finalize MP4 file. Returns true if ffmpeg exited cleanly with status 0.
    bool finish();

    bool isRecording() const noexcept { return m_pipe != nullptr; }
    int  framesWritten() const noexcept { return m_framesWritten; }
    const std::string& outputPath() const noexcept { return m_outputPath; }

private:
    FILE*       m_pipe = nullptr;
    int         m_width = 0;
    int         m_height = 0;
    int         m_framesWritten = 0;
    std::string m_outputPath;
};

}  // namespace forest3d
