#include "GlLoader.h"

#include <cstring>
#include <string>

namespace forest3d {

namespace {

template <typename T>
bool loadFn(GlGetProcAddressFn getProc, const char* name, T& outFn, const char** outError) {
    void* p = getProc(name);
    if (!p) {
        if (outError) {
            static thread_local std::string errBuf;
            errBuf = std::string("Missing OpenGL function: ") + name;
            *outError = errBuf.c_str();
        }
        return false;
    }
    static_assert(sizeof(T) == sizeof(void*), "Function pointer size mismatch");
    std::memcpy(&outFn, &p, sizeof(void*));
    return true;
}

bool hasExtension(const GlApi& api, const char* extName) {
    GLint numExt = 0;
    glGetIntegerv(GL_NUM_EXTENSIONS, &numExt);
    for (GLint i = 0; i < numExt; ++i) {
        const GLubyte* s = api.getStringi(GL_EXTENSIONS, static_cast<GLuint>(i));
        if (s && std::strcmp(reinterpret_cast<const char*>(s), extName) == 0) {
            return true;
        }
    }
    return false;
}

}  // namespace

bool GlApi::load(GlGetProcAddressFn getProc, const char** outError) {
    loaded = false;
    if (!getProc) {
        if (outError) *outError = "GlApi::load called with null getProc";
        return false;
    }

    glGetIntegerv(GL_MAJOR_VERSION, &majorVersion);
    glGetIntegerv(GL_MINOR_VERSION, &minorVersion);
    if (majorVersion < 4 || (majorVersion == 4 && minorVersion < 5)) {
        if (outError) {
            static thread_local std::string errBuf;
            errBuf = "OpenGL 4.5+ Core required, got " +
                     std::to_string(majorVersion) + "." + std::to_string(minorVersion);
            *outError = errBuf.c_str();
        }
        return false;
    }

#define F3D_LOAD(name) \
    if (!loadFn(getProc, "gl" #name, this->name##_unused_fix, outError)) return false

    // Explicit loads (avoiding token-pasting case mismatches)
    bool ok = true;
    ok = ok && loadFn(getProc, "glActiveTexture", activeTexture, outError);
    ok = ok && loadFn(getProc, "glAttachShader", attachShader, outError);
    ok = ok && loadFn(getProc, "glBeginQuery", beginQuery, outError);
    ok = ok && loadFn(getProc, "glBindBuffer", bindBuffer, outError);
    ok = ok && loadFn(getProc, "glBindBufferBase", bindBufferBase, outError);
    ok = ok && loadFn(getProc, "glBindFramebuffer", bindFramebuffer, outError);
    ok = ok && loadFn(getProc, "glBindImageTexture", bindImageTexture, outError);
    ok = ok && loadFn(getProc, "glBindSampler", bindSampler, outError);
    ok = ok && loadFn(getProc, "glBindVertexArray", bindVertexArray, outError);
    ok = ok && loadFn(getProc, "glBlitFramebuffer", blitFramebuffer, outError);
    ok = ok && loadFn(getProc, "glBufferData", bufferData, outError);
    ok = ok && loadFn(getProc, "glBufferSubData", bufferSubData, outError);
    ok = ok && loadFn(getProc, "glCheckFramebufferStatus", checkFramebufferStatus, outError);
    ok = ok && loadFn(getProc, "glClearBufferfv", clearBufferfv, outError);
    ok = ok && loadFn(getProc, "glClearBufferuiv", clearBufferuiv, outError);
    ok = ok && loadFn(getProc, "glCompileShader", compileShader, outError);
    ok = ok && loadFn(getProc, "glCompressedTexSubImage3D", compressedTexSubImage3D, outError);
    ok = ok && loadFn(getProc, "glCreateProgram", createProgram, outError);
    ok = ok && loadFn(getProc, "glCreateShader", createShader, outError);
    ok = ok && loadFn(getProc, "glDeleteBuffers", deleteBuffers, outError);
    ok = ok && loadFn(getProc, "glDeleteFramebuffers", deleteFramebuffers, outError);
    ok = ok && loadFn(getProc, "glDeleteProgram", deleteProgram, outError);
    ok = ok && loadFn(getProc, "glDeleteQueries", deleteQueries, outError);
    ok = ok && loadFn(getProc, "glDeleteSamplers", deleteSamplers, outError);
    ok = ok && loadFn(getProc, "glDeleteShader", deleteShader, outError);
    ok = ok && loadFn(getProc, "glDeleteVertexArrays", deleteVertexArrays, outError);
    ok = ok && loadFn(getProc, "glDispatchCompute", dispatchCompute, outError);
    ok = ok && loadFn(getProc, "glDrawArraysIndirect", drawArraysIndirect, outError);
    ok = ok && loadFn(getProc, "glDrawBuffers", drawBuffers, outError);
    ok = ok && loadFn(getProc, "glDrawElementsBaseVertex", drawElementsBaseVertex, outError);
    ok = ok && loadFn(getProc, "glDrawElementsIndirect", drawElementsIndirect, outError);
    ok = ok && loadFn(getProc, "glEnableVertexAttribArray", enableVertexAttribArray, outError);
    ok = ok && loadFn(getProc, "glEndQuery", endQuery, outError);
    ok = ok && loadFn(getProc, "glFramebufferTexture2D", framebufferTexture2D, outError);
    ok = ok && loadFn(getProc, "glFramebufferTextureLayer", framebufferTextureLayer, outError);
    ok = ok && loadFn(getProc, "glGenBuffers", genBuffers, outError);
    ok = ok && loadFn(getProc, "glGenFramebuffers", genFramebuffers, outError);
    ok = ok && loadFn(getProc, "glGenQueries", genQueries, outError);
    ok = ok && loadFn(getProc, "glGenSamplers", genSamplers, outError);
    ok = ok && loadFn(getProc, "glGenVertexArrays", genVertexArrays, outError);
    ok = ok && loadFn(getProc, "glGenerateMipmap", generateMipmap, outError);
    ok = ok && loadFn(getProc, "glGetBufferSubData", getBufferSubData, outError);
    ok = ok && loadFn(getProc, "glGetProgramInfoLog", getProgramInfoLog, outError);
    ok = ok && loadFn(getProc, "glGetProgramiv", getProgramiv, outError);
    ok = ok && loadFn(getProc, "glGetQueryObjecti64v", getQueryObjecti64v, outError);
    ok = ok && loadFn(getProc, "glGetQueryObjectiv", getQueryObjectiv, outError);
    ok = ok && loadFn(getProc, "glGetQueryObjectui64v", getQueryObjectui64v, outError);
    ok = ok && loadFn(getProc, "glGetShaderInfoLog", getShaderInfoLog, outError);
    ok = ok && loadFn(getProc, "glGetShaderiv", getShaderiv, outError);
    ok = ok && loadFn(getProc, "glGetStringi", getStringi, outError);
    ok = ok && loadFn(getProc, "glGetUniformLocation", getUniformLocation, outError);
    ok = ok && loadFn(getProc, "glLinkProgram", linkProgram, outError);
    ok = ok && loadFn(getProc, "glMemoryBarrier", memoryBarrier, outError);
    ok = ok && loadFn(getProc, "glMultiDrawElementsIndirect", multiDrawElementsIndirect, outError);
    ok = ok && loadFn(getProc, "glSamplerParameterf", samplerParameterf, outError);
    ok = ok && loadFn(getProc, "glSamplerParameterfv", samplerParameterfv, outError);
    ok = ok && loadFn(getProc, "glSamplerParameteri", samplerParameteri, outError);
    ok = ok && loadFn(getProc, "glShaderSource", shaderSource, outError);
    ok = ok && loadFn(getProc, "glTexImage3D", texImage3D, outError);
    ok = ok && loadFn(getProc, "glTexStorage2D", texStorage2D, outError);
    ok = ok && loadFn(getProc, "glTexStorage3D", texStorage3D, outError);
    ok = ok && loadFn(getProc, "glTexSubImage3D", texSubImage3D, outError);
    ok = ok && loadFn(getProc, "glUniform1f", uniform1f, outError);
    ok = ok && loadFn(getProc, "glUniform1i", uniform1i, outError);
    ok = ok && loadFn(getProc, "glUniform1ui", uniform1ui, outError);
    ok = ok && loadFn(getProc, "glUniform1uiv", uniform1uiv, outError);
    ok = ok && loadFn(getProc, "glUniform2f", uniform2f, outError);
    ok = ok && loadFn(getProc, "glUniform2i", uniform2i, outError);
    ok = ok && loadFn(getProc, "glUniform3f", uniform3f, outError);
    ok = ok && loadFn(getProc, "glUniform3fv", uniform3fv, outError);
    ok = ok && loadFn(getProc, "glUniform4f", uniform4f, outError);
    ok = ok && loadFn(getProc, "glUniform4fv", uniform4fv, outError);
    ok = ok && loadFn(getProc, "glUniformMatrix4fv", uniformMatrix4fv, outError);
    ok = ok && loadFn(getProc, "glUseProgram", useProgram, outError);
    ok = ok && loadFn(getProc, "glVertexAttribDivisor", vertexAttribDivisor, outError);
    ok = ok && loadFn(getProc, "glVertexAttribIPointer", vertexAttribIPointer, outError);
    ok = ok && loadFn(getProc, "glVertexAttribPointer", vertexAttribPointer, outError);

#undef F3D_LOAD

    if (!ok) return false;

    hasShaderDrawParams = (majorVersion > 4 || (majorVersion == 4 && minorVersion >= 6)) ||
                          hasExtension(*this, "GL_ARB_shader_draw_parameters");
    hasBptc = hasExtension(*this, "GL_ARB_texture_compression_bptc");
    hasAnisotropy = (majorVersion > 4 || (majorVersion == 4 && minorVersion >= 6)) ||
                    hasExtension(*this, "GL_EXT_texture_filter_anisotropic") ||
                    hasExtension(*this, "GL_ARB_texture_filter_anisotropic");
    if (hasAnisotropy) {
        glGetFloatv(GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT, &maxAnisotropy);
        if (maxAnisotropy < 1.0f) maxAnisotropy = 1.0f;
        if (maxAnisotropy > 8.0f) maxAnisotropy = 8.0f;
    }

    loaded = true;
    return true;
}

}  // namespace forest3d
