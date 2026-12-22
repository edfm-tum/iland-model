#include "forest3d/VideoRecorder.h"

#include <cstddef>
#include <sstream>

#if defined(_WIN32)
#  define f3d_popen  _popen
#  define f3d_pclose _pclose
#else
#  define f3d_popen  popen
#  define f3d_pclose pclose
#endif

namespace forest3d {

VideoRecorder::~VideoRecorder() {
    if (m_pipe) finish();
}

bool VideoRecorder::start(const std::string& outputPath,
                          int width,
                          int height,
                          int fps,
                          int crf,
                          std::string* outError) {
    if (m_pipe) finish();
    if (width <= 0 || height <= 0 || fps <= 0 || outputPath.empty()) {
        if (outError) *outError = "Invalid VideoRecorder parameters";
        return false;
    }

    // libx264 yuv420p requires even dimensions
    if ((width & 1) != 0 || (height & 1) != 0) {
        if (outError) *outError = "VideoRecorder dimensions must be even for yuv420p";
        return false;
    }

    std::ostringstream cmd;
    cmd << "ffmpeg -y -loglevel error"
        << " -f rawvideo -pixel_format rgba"
        << " -video_size " << width << "x" << height
        << " -framerate " << fps
        << " -i pipe:0"
        << " -vf vflip"
        << " -c:v libx264 -pix_fmt yuv420p -preset fast -crf " << crf
        << " -movflags +faststart"
        << " \"" << outputPath << "\"";

    m_pipe = f3d_popen(cmd.str().c_str(), "w");
    if (!m_pipe) {
        if (outError) *outError = "Failed to launch ffmpeg subprocess";
        return false;
    }

    m_width = width;
    m_height = height;
    m_framesWritten = 0;
    m_outputPath = outputPath;
    return true;
}

bool VideoRecorder::writeFrame(const uint8_t* rgbaBottomUp, int width, int height) {
    if (!m_pipe || !rgbaBottomUp || width != m_width || height != m_height) {
        return false;
    }
    const size_t totalBytes = static_cast<size_t>(width) * static_cast<size_t>(height) * 4u;
    const size_t written = std::fwrite(rgbaBottomUp, 1, totalBytes, m_pipe);
    if (written != totalBytes) {
        return false;
    }
    ++m_framesWritten;
    return true;
}

bool VideoRecorder::finish() {
    if (!m_pipe) return false;
    std::fflush(m_pipe);
    const int status = f3d_pclose(m_pipe);
    m_pipe = nullptr;
    m_width = 0;
    m_height = 0;
    return status == 0;
}

}  // namespace forest3d
