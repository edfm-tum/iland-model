#pragma once

// =============================================================================
// forest3d — Self-Contained OpenGL 4.5 Core Function Table
// =============================================================================
// Decouples ForestRenderer from Qt's OpenGL function wrappers and GLAD so the
// exact same renderer runs inside QOpenGLWidget (QOpenGLContext::getProcAddress)
// and headless EGL 1.5 surfaceless contexts (eglGetProcAddress).
// =============================================================================

#include <cstddef>
#include <cstdint>

#if defined(_WIN32)
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#  include <GL/gl.h>
#  define F3D_APIENTRY APIENTRY
#else
#  include <GL/gl.h>
#  define F3D_APIENTRY
#endif

// -----------------------------------------------------------------------------
// Standard OpenGL 4.5 Core / extension types & constants (guarded for headers)
// -----------------------------------------------------------------------------
#ifndef GL_GLEXT_VERSION
using GLchar     = char;
using GLsizeiptr = std::ptrdiff_t;
using GLintptr   = std::ptrdiff_t;
using GLuint64   = std::uint64_t;
using GLint64    = std::int64_t;
using GLsync     = struct __GLsync*;
#endif

#ifndef GL_TEXTURE_2D_ARRAY
#  define GL_TEXTURE_2D_ARRAY 0x8C1A
#endif
#ifndef GL_TEXTURE_3D
#  define GL_TEXTURE_3D 0x806F
#endif
#ifndef GL_ARRAY_BUFFER
#  define GL_ARRAY_BUFFER 0x8892
#endif
#ifndef GL_ELEMENT_ARRAY_BUFFER
#  define GL_ELEMENT_ARRAY_BUFFER 0x8893
#endif
#ifndef GL_UNIFORM_BUFFER
#  define GL_UNIFORM_BUFFER 0x8A11
#endif
#ifndef GL_SHADER_STORAGE_BUFFER
#  define GL_SHADER_STORAGE_BUFFER 0x90D2
#endif
#ifndef GL_DRAW_INDIRECT_BUFFER
#  define GL_DRAW_INDIRECT_BUFFER 0x8F3F
#endif
#ifndef GL_DISPATCH_INDIRECT_BUFFER
#  define GL_DISPATCH_INDIRECT_BUFFER 0x90EE
#endif
#ifndef GL_STATIC_DRAW
#  define GL_STATIC_DRAW 0x88E4
#endif
#ifndef GL_DYNAMIC_DRAW
#  define GL_DYNAMIC_DRAW 0x88E8
#endif
#ifndef GL_DYNAMIC_COPY
#  define GL_DYNAMIC_COPY 0x88EA
#endif
#ifndef GL_STREAM_DRAW
#  define GL_STREAM_DRAW 0x88E0
#endif
#ifndef GL_READ_ONLY
#  define GL_READ_ONLY 0x88B8
#endif
#ifndef GL_WRITE_ONLY
#  define GL_WRITE_ONLY 0x88B9
#endif
#ifndef GL_READ_WRITE
#  define GL_READ_WRITE 0x88BA
#endif
#ifndef GL_MAP_READ_BIT
#  define GL_MAP_READ_BIT 0x0001
#endif
#ifndef GL_MAP_WRITE_BIT
#  define GL_MAP_WRITE_BIT 0x0002
#endif
#ifndef GL_VERTEX_SHADER
#  define GL_VERTEX_SHADER 0x8B31
#endif
#ifndef GL_FRAGMENT_SHADER
#  define GL_FRAGMENT_SHADER 0x8B30
#endif
#ifndef GL_COMPUTE_SHADER
#  define GL_COMPUTE_SHADER 0x91B9
#endif
#ifndef GL_COMPILE_STATUS
#  define GL_COMPILE_STATUS 0x8B81
#endif
#ifndef GL_LINK_STATUS
#  define GL_LINK_STATUS 0x8B82
#endif
#ifndef GL_INFO_LOG_LENGTH
#  define GL_INFO_LOG_LENGTH 0x8B84
#endif
#ifndef GL_FRAMEBUFFER
#  define GL_FRAMEBUFFER 0x8D40
#endif
#ifndef GL_READ_FRAMEBUFFER
#  define GL_READ_FRAMEBUFFER 0x8CA8
#endif
#ifndef GL_DRAW_FRAMEBUFFER
#  define GL_DRAW_FRAMEBUFFER 0x8CA9
#endif
#ifndef GL_FRAMEBUFFER_COMPLETE
#  define GL_FRAMEBUFFER_COMPLETE 0x8CD5
#endif
#ifndef GL_COLOR_ATTACHMENT0
#  define GL_COLOR_ATTACHMENT0 0x8CE0
#endif
#ifndef GL_COLOR_ATTACHMENT1
#  define GL_COLOR_ATTACHMENT1 0x8CE1
#endif
#ifndef GL_DEPTH_ATTACHMENT
#  define GL_DEPTH_ATTACHMENT 0x8D00
#endif
#ifndef GL_RGBA16F
#  define GL_RGBA16F 0x881A
#endif
#ifndef GL_RGBA32F
#  define GL_RGBA32F 0x8814
#endif
#ifndef GL_RGB10_A2
#  define GL_RGB10_A2 0x8059
#endif
#ifndef GL_R32F
#  define GL_R32F 0x822E
#endif
#ifndef GL_R16F
#  define GL_R16F 0x822D
#endif
#ifndef GL_R8
#  define GL_R8 0x8229
#endif
#ifndef GL_RG32UI
#  define GL_RG32UI 0x823C
#endif
#ifndef GL_RG_INTEGER
#  define GL_RG_INTEGER 0x8228
#endif
#ifndef GL_RED
#  define GL_RED 0x1903
#endif
#ifndef GL_RG
#  define GL_RG 0x8227
#endif
#ifndef GL_SRGB8_ALPHA8
#  define GL_SRGB8_ALPHA8 0x8C43
#endif
#ifndef GL_RGBA8
#  define GL_RGBA8 0x8058
#endif
#ifndef GL_DEPTH_COMPONENT24
#  define GL_DEPTH_COMPONENT24 0x81A6
#endif
#ifndef GL_DEPTH_COMPONENT32F
#  define GL_DEPTH_COMPONENT32F 0x8CAC
#endif
#ifndef GL_COMPRESSED_RGBA_BPTC_UNORM
#  define GL_COMPRESSED_RGBA_BPTC_UNORM 0x8E8C
#endif
#ifndef GL_COMPRESSED_SRGB_ALPHA_BPTC_UNORM
#  define GL_COMPRESSED_SRGB_ALPHA_BPTC_UNORM 0x8E8D
#endif
#ifndef GL_COMPRESSED_RGBA_S3TC_DXT5_EXT
#  define GL_COMPRESSED_RGBA_S3TC_DXT5_EXT 0x83F3
#endif
#ifndef GL_COMPRESSED_SRGB_ALPHA_S3TC_DXT5_EXT
#  define GL_COMPRESSED_SRGB_ALPHA_S3TC_DXT5_EXT 0x8C4F
#endif
#ifndef GL_COMPRESSED_SRGB_S3TC_DXT1_EXT
#  define GL_COMPRESSED_SRGB_S3TC_DXT1_EXT 0x8C4C
#endif
#ifndef GL_CLAMP_TO_EDGE
#  define GL_CLAMP_TO_EDGE 0x812F
#endif
#ifndef GL_CLAMP_TO_BORDER
#  define GL_CLAMP_TO_BORDER 0x812D
#endif
#ifndef GL_TEXTURE_BORDER_COLOR
#  define GL_TEXTURE_BORDER_COLOR 0x1004
#endif
#ifndef GL_TEXTURE_MAX_LEVEL
#  define GL_TEXTURE_MAX_LEVEL 0x813D
#endif
#ifndef GL_TEXTURE_BASE_LEVEL
#  define GL_TEXTURE_BASE_LEVEL 0x813C
#endif
#ifndef GL_TEXTURE_MAX_ANISOTROPY_EXT
#  define GL_TEXTURE_MAX_ANISOTROPY_EXT 0x84FE
#endif
#ifndef GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT
#  define GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT 0x84FF
#endif
#ifndef GL_TEXTURE_COMPARE_MODE
#  define GL_TEXTURE_COMPARE_MODE 0x884C
#endif
#ifndef GL_TEXTURE_COMPARE_FUNC
#  define GL_TEXTURE_COMPARE_FUNC 0x884D
#endif
#ifndef GL_COMPARE_REF_TO_TEXTURE
#  define GL_COMPARE_REF_TO_TEXTURE 0x884E
#endif
#ifndef GL_TEXTURE0
#  define GL_TEXTURE0 0x84C0
#endif
#ifndef GL_ACTIVE_TEXTURE
#  define GL_ACTIVE_TEXTURE 0x84E0
#endif
#ifndef GL_DRAW_FRAMEBUFFER_BINDING
#  define GL_DRAW_FRAMEBUFFER_BINDING 0x8CA6
#endif
#ifndef GL_SHADER_STORAGE_BARRIER_BIT
#  define GL_SHADER_STORAGE_BARRIER_BIT 0x00002000
#endif
#ifndef GL_COMMAND_BARRIER_BIT
#  define GL_COMMAND_BARRIER_BIT 0x00000040
#endif
#ifndef GL_TEXTURE_FETCH_BARRIER_BIT
#  define GL_TEXTURE_FETCH_BARRIER_BIT 0x00000008
#endif
#ifndef GL_SHADER_IMAGE_ACCESS_BARRIER_BIT
#  define GL_SHADER_IMAGE_ACCESS_BARRIER_BIT 0x00000020
#endif
#ifndef GL_BUFFER_UPDATE_BARRIER_BIT
#  define GL_BUFFER_UPDATE_BARRIER_BIT 0x00000200
#endif
#ifndef GL_ALL_BARRIER_BITS
#  define GL_ALL_BARRIER_BITS 0xFFFFFFFFu
#endif
#ifndef GL_TIME_ELAPSED
#  define GL_TIME_ELAPSED 0x88BF
#endif
#ifndef GL_QUERY_RESULT
#  define GL_QUERY_RESULT 0x8866
#endif
#ifndef GL_QUERY_RESULT_AVAILABLE
#  define GL_QUERY_RESULT_AVAILABLE 0x8867
#endif
#ifndef GL_NUM_EXTENSIONS
#  define GL_NUM_EXTENSIONS 0x821D
#endif
#ifndef GL_MAJOR_VERSION
#  define GL_MAJOR_VERSION 0x821B
#endif
#ifndef GL_MINOR_VERSION
#  define GL_MINOR_VERSION 0x821C
#endif
#ifndef GL_FRAMEBUFFER_SRGB
#  define GL_FRAMEBUFFER_SRGB 0x8DB9
#endif
#ifndef GL_HALF_FLOAT
#  define GL_HALF_FLOAT 0x140B
#endif
#ifndef GL_UNSIGNED_INT_2_10_10_10_REV
#  define GL_UNSIGNED_INT_2_10_10_10_REV 0x8368
#endif
#ifndef GL_TEXTURE_WRAP_R
#  define GL_TEXTURE_WRAP_R 0x8072
#endif
#ifndef GL_PROGRAM_POINT_SIZE
#  define GL_PROGRAM_POINT_SIZE 0x8642
#endif

namespace forest3d {

using GlGetProcAddressFn = void* (*)(const char*);

// -----------------------------------------------------------------------------
// Function pointer typedefs
// -----------------------------------------------------------------------------
using PFN_glActiveTexture               = void (F3D_APIENTRY*)(GLenum);
using PFN_glAttachShader                = void (F3D_APIENTRY*)(GLuint, GLuint);
using PFN_glBindBuffer                  = void (F3D_APIENTRY*)(GLenum, GLuint);
using PFN_glBindBufferBase              = void (F3D_APIENTRY*)(GLenum, GLuint, GLuint);
using PFN_glBindFramebuffer             = void (F3D_APIENTRY*)(GLenum, GLuint);
using PFN_glBindImageTexture            = void (F3D_APIENTRY*)(GLuint, GLuint, GLint, GLboolean, GLint, GLenum, GLenum);
using PFN_glBindSampler                 = void (F3D_APIENTRY*)(GLuint, GLuint);
using PFN_glBindVertexArray             = void (F3D_APIENTRY*)(GLuint);
using PFN_glBlitFramebuffer             = void (F3D_APIENTRY*)(GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLbitfield, GLenum);
using PFN_glBufferData                  = void (F3D_APIENTRY*)(GLenum, GLsizeiptr, const void*, GLenum);
using PFN_glBufferSubData               = void (F3D_APIENTRY*)(GLenum, GLintptr, GLsizeiptr, const void*);
using PFN_glCheckFramebufferStatus      = GLenum (F3D_APIENTRY*)(GLenum);
using PFN_glClearBufferfv               = void (F3D_APIENTRY*)(GLenum, GLint, const GLfloat*);
using PFN_glClearBufferuiv              = void (F3D_APIENTRY*)(GLenum, GLint, const GLuint*);
using PFN_glCompileShader               = void (F3D_APIENTRY*)(GLuint);
using PFN_glCompressedTexSubImage3D     = void (F3D_APIENTRY*)(GLenum, GLint, GLint, GLint, GLint, GLsizei, GLsizei, GLsizei, GLenum, GLsizei, const void*);
using PFN_glCreateProgram               = GLuint (F3D_APIENTRY*)();
using PFN_glCreateShader                = GLuint (F3D_APIENTRY*)(GLenum);
using PFN_glDeleteBuffers               = void (F3D_APIENTRY*)(GLsizei, const GLuint*);
using PFN_glDeleteFramebuffers          = void (F3D_APIENTRY*)(GLsizei, const GLuint*);
using PFN_glDeleteProgram               = void (F3D_APIENTRY*)(GLuint);
using PFN_glDeleteQueries               = void (F3D_APIENTRY*)(GLsizei, const GLuint*);
using PFN_glDeleteSamplers              = void (F3D_APIENTRY*)(GLsizei, const GLuint*);
using PFN_glDeleteShader                = void (F3D_APIENTRY*)(GLuint);
using PFN_glDeleteVertexArrays          = void (F3D_APIENTRY*)(GLsizei, const GLuint*);
using PFN_glDispatchCompute             = void (F3D_APIENTRY*)(GLuint, GLuint, GLuint);
using PFN_glDrawArraysIndirect          = void (F3D_APIENTRY*)(GLenum, const void*);
using PFN_glDrawBuffers                 = void (F3D_APIENTRY*)(GLsizei, const GLenum*);
using PFN_glEnableVertexAttribArray     = void (F3D_APIENTRY*)(GLuint);
using PFN_glFramebufferTexture2D        = void (F3D_APIENTRY*)(GLenum, GLenum, GLenum, GLuint, GLint);
using PFN_glFramebufferTextureLayer     = void (F3D_APIENTRY*)(GLenum, GLenum, GLuint, GLint, GLint);
using PFN_glGenBuffers                  = void (F3D_APIENTRY*)(GLsizei, GLuint*);
using PFN_glGenFramebuffers             = void (F3D_APIENTRY*)(GLsizei, GLuint*);
using PFN_glGenQueries                  = void (F3D_APIENTRY*)(GLsizei, GLuint*);
using PFN_glGenSamplers                 = void (F3D_APIENTRY*)(GLsizei, GLuint*);
using PFN_glGenVertexArrays             = void (F3D_APIENTRY*)(GLsizei, GLuint*);
using PFN_glGenerateMipmap              = void (F3D_APIENTRY*)(GLenum);
using PFN_glGetBufferSubData            = void (F3D_APIENTRY*)(GLenum, GLintptr, GLsizeiptr, void*);
using PFN_glGetProgramInfoLog           = void (F3D_APIENTRY*)(GLuint, GLsizei, GLsizei*, GLchar*);
using PFN_glGetProgramiv                = void (F3D_APIENTRY*)(GLuint, GLenum, GLint*);
using PFN_glGetQueryObjecti64v          = void (F3D_APIENTRY*)(GLuint, GLenum, GLint64*);
using PFN_glGetQueryObjectiv            = void (F3D_APIENTRY*)(GLuint, GLenum, GLint*);
using PFN_glGetQueryObjectui64v         = void (F3D_APIENTRY*)(GLuint, GLenum, GLuint64*);
using PFN_glGetShaderInfoLog            = void (F3D_APIENTRY*)(GLuint, GLsizei, GLsizei*, GLchar*);
using PFN_glGetShaderiv                 = void (F3D_APIENTRY*)(GLuint, GLenum, GLint*);
using PFN_glGetStringi                  = const GLubyte* (F3D_APIENTRY*)(GLenum, GLuint);
using PFN_glGetUniformLocation          = GLint (F3D_APIENTRY*)(GLuint, const GLchar*);
using PFN_glBeginQuery                  = void (F3D_APIENTRY*)(GLenum, GLuint);
using PFN_glEndQuery                    = void (F3D_APIENTRY*)(GLenum);
using PFN_glLinkProgram                 = void (F3D_APIENTRY*)(GLuint);
using PFN_glMemoryBarrier               = void (F3D_APIENTRY*)(GLbitfield);
using PFN_glMultiDrawElementsIndirect   = void (F3D_APIENTRY*)(GLenum, GLenum, const void*, GLsizei, GLsizei);
using PFN_glDrawElementsIndirect        = void (F3D_APIENTRY*)(GLenum, GLenum, const void*);
using PFN_glSamplerParameterf           = void (F3D_APIENTRY*)(GLuint, GLenum, GLfloat);
using PFN_glSamplerParameterfv          = void (F3D_APIENTRY*)(GLuint, GLenum, const GLfloat*);
using PFN_glSamplerParameteri           = void (F3D_APIENTRY*)(GLuint, GLenum, GLint);
using PFN_glShaderSource                = void (F3D_APIENTRY*)(GLuint, GLsizei, const GLchar* const*, const GLint*);
using PFN_glTexImage3D                  = void (F3D_APIENTRY*)(GLenum, GLint, GLint, GLsizei, GLsizei, GLsizei, GLint, GLenum, GLenum, const void*);
using PFN_glTexStorage2D                = void (F3D_APIENTRY*)(GLenum, GLsizei, GLenum, GLsizei, GLsizei);
using PFN_glTexStorage3D                = void (F3D_APIENTRY*)(GLenum, GLsizei, GLenum, GLsizei, GLsizei, GLsizei);
using PFN_glTexSubImage3D               = void (F3D_APIENTRY*)(GLenum, GLint, GLint, GLint, GLint, GLsizei, GLsizei, GLsizei, GLenum, GLenum, const void*);
using PFN_glUniform1f                   = void (F3D_APIENTRY*)(GLint, GLfloat);
using PFN_glUniform1i                   = void (F3D_APIENTRY*)(GLint, GLint);
using PFN_glUniform1ui                  = void (F3D_APIENTRY*)(GLint, GLuint);
using PFN_glUniform1uiv                 = void (F3D_APIENTRY*)(GLint, GLsizei, const GLuint*);
using PFN_glUniform2f                   = void (F3D_APIENTRY*)(GLint, GLfloat, GLfloat);
using PFN_glUniform2i                   = void (F3D_APIENTRY*)(GLint, GLint, GLint);
using PFN_glUniform3f                   = void (F3D_APIENTRY*)(GLint, GLfloat, GLfloat, GLfloat);
using PFN_glUniform3fv                  = void (F3D_APIENTRY*)(GLint, GLsizei, const GLfloat*);
using PFN_glUniform4f                   = void (F3D_APIENTRY*)(GLint, GLfloat, GLfloat, GLfloat, GLfloat);
using PFN_glUniform4fv                  = void (F3D_APIENTRY*)(GLint, GLsizei, const GLfloat*);
using PFN_glUniformMatrix4fv            = void (F3D_APIENTRY*)(GLint, GLsizei, GLboolean, const GLfloat*);
using PFN_glUseProgram                  = void (F3D_APIENTRY*)(GLuint);
using PFN_glVertexAttribDivisor         = void (F3D_APIENTRY*)(GLuint, GLuint);
using PFN_glVertexAttribIPointer        = void (F3D_APIENTRY*)(GLuint, GLint, GLenum, GLsizei, const void*);
using PFN_glVertexAttribPointer         = void (F3D_APIENTRY*)(GLuint, GLint, GLenum, GLboolean, GLsizei, const void*);
using PFN_glDrawElementsBaseVertex      = void (F3D_APIENTRY*)(GLenum, GLsizei, GLenum, const void*, GLint);

// -----------------------------------------------------------------------------
// Function table
// -----------------------------------------------------------------------------
struct GlApi {
    bool loaded = false;
    int  majorVersion = 0;
    int  minorVersion = 0;
    bool hasShaderDrawParams = false;
    bool hasAnisotropy = false;
    bool hasBptc = false;
    float maxAnisotropy = 1.0f;

    PFN_glActiveTexture             activeTexture = nullptr;
    PFN_glAttachShader              attachShader = nullptr;
    PFN_glBeginQuery                beginQuery = nullptr;
    PFN_glBindBuffer                bindBuffer = nullptr;
    PFN_glBindBufferBase            bindBufferBase = nullptr;
    PFN_glBindFramebuffer           bindFramebuffer = nullptr;
    PFN_glBindImageTexture          bindImageTexture = nullptr;
    PFN_glBindSampler               bindSampler = nullptr;
    PFN_glBindVertexArray           bindVertexArray = nullptr;
    PFN_glBlitFramebuffer           blitFramebuffer = nullptr;
    PFN_glBufferData                bufferData = nullptr;
    PFN_glBufferSubData             bufferSubData = nullptr;
    PFN_glCheckFramebufferStatus    checkFramebufferStatus = nullptr;
    PFN_glClearBufferfv             clearBufferfv = nullptr;
    PFN_glClearBufferuiv            clearBufferuiv = nullptr;
    PFN_glCompileShader             compileShader = nullptr;
    PFN_glCompressedTexSubImage3D   compressedTexSubImage3D = nullptr;
    PFN_glCreateProgram             createProgram = nullptr;
    PFN_glCreateShader              createShader = nullptr;
    PFN_glDeleteBuffers             deleteBuffers = nullptr;
    PFN_glDeleteFramebuffers        deleteFramebuffers = nullptr;
    PFN_glDeleteProgram             deleteProgram = nullptr;
    PFN_glDeleteQueries             deleteQueries = nullptr;
    PFN_glDeleteSamplers            deleteSamplers = nullptr;
    PFN_glDeleteShader              deleteShader = nullptr;
    PFN_glDeleteVertexArrays        deleteVertexArrays = nullptr;
    PFN_glDispatchCompute           dispatchCompute = nullptr;
    PFN_glDrawArraysIndirect        drawArraysIndirect = nullptr;
    PFN_glDrawBuffers               drawBuffers = nullptr;
    PFN_glDrawElementsBaseVertex    drawElementsBaseVertex = nullptr;
    PFN_glDrawElementsIndirect      drawElementsIndirect = nullptr;
    PFN_glEnableVertexAttribArray   enableVertexAttribArray = nullptr;
    PFN_glEndQuery                  endQuery = nullptr;
    PFN_glFramebufferTexture2D      framebufferTexture2D = nullptr;
    PFN_glFramebufferTextureLayer   framebufferTextureLayer = nullptr;
    PFN_glGenBuffers                genBuffers = nullptr;
    PFN_glGenFramebuffers           genFramebuffers = nullptr;
    PFN_glGenQueries                genQueries = nullptr;
    PFN_glGenSamplers               genSamplers = nullptr;
    PFN_glGenVertexArrays           genVertexArrays = nullptr;
    PFN_glGenerateMipmap            generateMipmap = nullptr;
    PFN_glGetBufferSubData          getBufferSubData = nullptr;
    PFN_glGetProgramInfoLog         getProgramInfoLog = nullptr;
    PFN_glGetProgramiv              getProgramiv = nullptr;
    PFN_glGetQueryObjecti64v        getQueryObjecti64v = nullptr;
    PFN_glGetQueryObjectiv          getQueryObjectiv = nullptr;
    PFN_glGetQueryObjectui64v       getQueryObjectui64v = nullptr;
    PFN_glGetShaderInfoLog          getShaderInfoLog = nullptr;
    PFN_glGetShaderiv               getShaderiv = nullptr;
    PFN_glGetStringi                getStringi = nullptr;
    PFN_glGetUniformLocation        getUniformLocation = nullptr;
    PFN_glLinkProgram               linkProgram = nullptr;
    PFN_glMemoryBarrier             memoryBarrier = nullptr;
    PFN_glMultiDrawElementsIndirect multiDrawElementsIndirect = nullptr;
    PFN_glSamplerParameterf         samplerParameterf = nullptr;
    PFN_glSamplerParameterfv        samplerParameterfv = nullptr;
    PFN_glSamplerParameteri         samplerParameteri = nullptr;
    PFN_glShaderSource              shaderSource = nullptr;
    PFN_glTexImage3D                texImage3D = nullptr;
    PFN_glTexStorage2D              texStorage2D = nullptr;
    PFN_glTexStorage3D              texStorage3D = nullptr;
    PFN_glTexSubImage3D             texSubImage3D = nullptr;
    PFN_glUniform1f                 uniform1f = nullptr;
    PFN_glUniform1i                 uniform1i = nullptr;
    PFN_glUniform1ui                uniform1ui = nullptr;
    PFN_glUniform1uiv               uniform1uiv = nullptr;
    PFN_glUniform2f                 uniform2f = nullptr;
    PFN_glUniform2i                 uniform2i = nullptr;
    PFN_glUniform3f                 uniform3f = nullptr;
    PFN_glUniform3fv                uniform3fv = nullptr;
    PFN_glUniform4f                 uniform4f = nullptr;
    PFN_glUniform4fv                uniform4fv = nullptr;
    PFN_glUniformMatrix4fv          uniformMatrix4fv = nullptr;
    PFN_glUseProgram                useProgram = nullptr;
    PFN_glVertexAttribDivisor       vertexAttribDivisor = nullptr;
    PFN_glVertexAttribIPointer      vertexAttribIPointer = nullptr;
    PFN_glVertexAttribPointer       vertexAttribPointer = nullptr;

    bool load(GlGetProcAddressFn getProc, const char** outError = nullptr);
};

}  // namespace forest3d
