#pragma once

// Minimal OpenGL 4.5 core loader: only the entry points genie uses, resolved
// through SDL_GL_GetProcAddress after a context is current.

#include <cstddef>
#include <cstdint>
#include <string_view>

#if defined(_WIN32)
#define GENIE_GLAPI __stdcall
#else
#define GENIE_GLAPI
#endif

using GLenum = unsigned int;
using GLboolean = unsigned char;
using GLbitfield = unsigned int;
using GLint = int;
using GLuint = unsigned int;
using GLsizei = int;
using GLfloat = float;
using GLchar = char;
using GLubyte = unsigned char;
using GLsizeiptr = std::ptrdiff_t;
using GLintptr = std::ptrdiff_t;

namespace genie::gl {

inline constexpr GLenum FALSE_ = 0;
inline constexpr GLenum TRUE_ = 1;
inline constexpr GLenum TRIANGLES = 0x0004;
inline constexpr GLenum TRIANGLE_STRIP = 0x0005;
inline constexpr GLenum UNSIGNED_BYTE = 0x1401;
inline constexpr GLenum UNSIGNED_SHORT = 0x1403;
inline constexpr GLenum UNSIGNED_INT = 0x1405;
inline constexpr GLenum FLOAT = 0x1406;
inline constexpr GLenum RGBA = 0x1908;
inline constexpr GLenum RGBA8 = 0x8058;
inline constexpr GLenum TEXTURE_2D = 0x0DE1;
inline constexpr GLenum TEXTURE_MIN_FILTER = 0x2801;
inline constexpr GLenum TEXTURE_MAG_FILTER = 0x2800;
inline constexpr GLenum TEXTURE_WRAP_S = 0x2802;
inline constexpr GLenum TEXTURE_WRAP_T = 0x2803;
inline constexpr GLenum NEAREST = 0x2600;
inline constexpr GLenum LINEAR = 0x2601;
inline constexpr GLenum LINEAR_MIPMAP_LINEAR = 0x2703;
inline constexpr GLenum CLAMP_TO_EDGE = 0x812F;
inline constexpr GLenum TEXTURE_MAX_LEVEL = 0x813D;
inline constexpr GLenum REPEAT = 0x2901;
inline constexpr GLenum BLEND = 0x0BE2;
inline constexpr GLenum ONE = 1;
inline constexpr GLenum SRC_ALPHA = 0x0302;
inline constexpr GLenum ONE_MINUS_SRC_ALPHA = 0x0303;
inline constexpr GLenum DEPTH_TEST = 0x0B71;
inline constexpr GLenum CULL_FACE = 0x0B44;
inline constexpr GLenum POLYGON_OFFSET_FILL = 0x8037;
inline constexpr GLenum FRONT = 0x0404;
inline constexpr GLenum BACK = 0x0405;
inline constexpr GLenum SCISSOR_TEST = 0x0C11;
inline constexpr GLenum LEQUAL = 0x0203;
inline constexpr GLenum TIME_ELAPSED = 0x88BF;
inline constexpr GLenum QUERY_RESULT = 0x8866;
inline constexpr GLenum QUERY_RESULT_AVAILABLE = 0x8867;
inline constexpr GLenum COLOR_BUFFER_BIT = 0x00004000;
inline constexpr GLenum DEPTH_BUFFER_BIT = 0x00000100;
inline constexpr GLenum ARRAY_BUFFER = 0x8892;
inline constexpr GLenum SHADER_STORAGE_BUFFER = 0x90D2;
inline constexpr GLenum ELEMENT_ARRAY_BUFFER = 0x8893;
inline constexpr GLenum COPY_READ_BUFFER = 0x8F36;
inline constexpr GLenum STATIC_DRAW = 0x88E4;
inline constexpr GLenum DYNAMIC_DRAW = 0x88E8;
inline constexpr GLenum STREAM_DRAW = 0x88E0;
inline constexpr GLenum VERTEX_SHADER = 0x8B31;
inline constexpr GLenum FRAGMENT_SHADER = 0x8B30;
inline constexpr GLenum COMPILE_STATUS = 0x8B81;
inline constexpr GLenum LINK_STATUS = 0x8B82;
inline constexpr GLenum INFO_LOG_LENGTH = 0x8B84;
inline constexpr GLenum TEXTURE0 = 0x84C0;
inline constexpr GLenum TEXTURE_2D_ARRAY = 0x8C1A;
inline constexpr GLenum R8 = 0x8229;
inline constexpr GLenum RED = 0x1903;
inline constexpr GLenum PACK_ALIGNMENT = 0x0D05;
inline constexpr GLenum UNPACK_ALIGNMENT = 0x0CF5;
inline constexpr GLenum VENDOR = 0x1F00;
inline constexpr GLenum RENDERER = 0x1F01;
inline constexpr GLenum VERSION = 0x1F02;
inline constexpr GLenum NO_ERROR_ = 0;
inline constexpr GLenum CW = 0x0900;
inline constexpr GLenum CCW = 0x0901;
inline constexpr GLenum FRAMEBUFFER = 0x8D40;
inline constexpr GLenum RENDERBUFFER = 0x8D41;
inline constexpr GLenum COLOR_ATTACHMENT0 = 0x8CE0;
inline constexpr GLenum DEPTH_ATTACHMENT = 0x8D00;
inline constexpr GLenum DEPTH_COMPONENT = 0x1902;
inline constexpr GLenum DEPTH_COMPONENT24 = 0x81A6;
inline constexpr GLenum FRAMEBUFFER_COMPLETE = 0x8CD5;

#define GENIE_GL_FUNCS(X) \
    X(void, Viewport, GLint, GLint, GLsizei, GLsizei) \
    X(void, Scissor, GLint, GLint, GLsizei, GLsizei) \
    X(void, ClearColor, GLfloat, GLfloat, GLfloat, GLfloat) \
    X(void, Clear, GLbitfield) \
    X(void, Enable, GLenum) \
    X(void, Disable, GLenum) \
    X(void, BlendFunc, GLenum, GLenum) \
    X(void, DepthFunc, GLenum) \
    X(void, DepthMask, GLboolean) \
    X(void, PolygonOffset, GLfloat, GLfloat) \
    X(void, CullFace, GLenum) \
    X(GLenum, GetError) \
    X(const GLubyte*, GetString, GLenum) \
    X(void, PixelStorei, GLenum, GLint) \
    X(void, ReadPixels, GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void*) \
    X(void, GenTextures, GLsizei, GLuint*) \
    X(void, DeleteTextures, GLsizei, const GLuint*) \
    X(void, BindTexture, GLenum, GLuint) \
    X(void, ActiveTexture, GLenum) \
    X(void, TexImage2D, GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void*) \
    X(void, CopyTexSubImage2D, GLenum, GLint, GLint, GLint, GLint, GLint, GLsizei, GLsizei) \
    X(void, TexParameteri, GLenum, GLenum, GLint) \
    X(void, TexImage3D, GLenum, GLint, GLint, GLsizei, GLsizei, GLsizei, GLint, GLenum, GLenum, const void*) \
    X(void, TexSubImage3D, GLenum, GLint, GLint, GLint, GLint, GLsizei, GLsizei, GLsizei, GLenum, GLenum, const void*) \
    X(void, GenerateMipmap, GLenum) \
    X(void, GenBuffers, GLsizei, GLuint*) \
    X(void, DeleteBuffers, GLsizei, const GLuint*) \
    X(void, BindBuffer, GLenum, GLuint) \
    X(void, BindBufferBase, GLenum, GLuint, GLuint) \
    X(void, BufferData, GLenum, GLsizeiptr, const void*, GLenum) \
    X(void, BufferSubData, GLenum, GLintptr, GLsizeiptr, const void*) \
    X(void, GetBufferSubData, GLenum, GLintptr, GLsizeiptr, void*) \
    X(void, GenVertexArrays, GLsizei, GLuint*) \
    X(void, DeleteVertexArrays, GLsizei, const GLuint*) \
    X(void, BindVertexArray, GLuint) \
    X(void, EnableVertexAttribArray, GLuint) \
    X(void, VertexAttribPointer, GLuint, GLint, GLenum, GLboolean, GLsizei, const void*) \
    X(void, DrawArrays, GLenum, GLint, GLsizei) \
    X(void, DrawElements, GLenum, GLsizei, GLenum, const void*) \
    X(GLuint, CreateShader, GLenum) \
    X(void, DeleteShader, GLuint) \
    X(void, ShaderSource, GLuint, GLsizei, const GLchar* const*, const GLint*) \
    X(void, CompileShader, GLuint) \
    X(void, GetShaderiv, GLuint, GLenum, GLint*) \
    X(void, GetShaderInfoLog, GLuint, GLsizei, GLsizei*, GLchar*) \
    X(GLuint, CreateProgram) \
    X(void, DeleteProgram, GLuint) \
    X(void, AttachShader, GLuint, GLuint) \
    X(void, LinkProgram, GLuint) \
    X(void, GetProgramiv, GLuint, GLenum, GLint*) \
    X(void, GetProgramInfoLog, GLuint, GLsizei, GLsizei*, GLchar*) \
    X(void, UseProgram, GLuint) \
    X(GLint, GetUniformLocation, GLuint, const GLchar*) \
    X(void, Uniform1i, GLint, GLint) \
    X(void, Uniform1f, GLint, GLfloat) \
    X(void, Uniform2i, GLint, GLint, GLint) \
    X(void, Uniform2f, GLint, GLfloat, GLfloat) \
    X(void, Uniform3f, GLint, GLfloat, GLfloat, GLfloat) \
    X(void, Uniform4f, GLint, GLfloat, GLfloat, GLfloat, GLfloat) \
    X(void, Uniform4fv, GLint, GLsizei, const GLfloat*) \
    X(void, UniformMatrix4fv, GLint, GLsizei, GLboolean, const GLfloat*) \
    X(void, FrontFace, GLenum) \
    X(void, GenFramebuffers, GLsizei, GLuint*) \
    X(void, DeleteFramebuffers, GLsizei, const GLuint*) \
    X(void, BindFramebuffer, GLenum, GLuint) \
    X(void, FramebufferTexture2D, GLenum, GLenum, GLenum, GLuint, GLint) \
    X(GLenum, CheckFramebufferStatus, GLenum) \
    X(void, GenRenderbuffers, GLsizei, GLuint*) \
    X(void, DeleteRenderbuffers, GLsizei, const GLuint*) \
    X(void, BindRenderbuffer, GLenum, GLuint) \
    X(void, RenderbufferStorage, GLenum, GLenum, GLsizei, GLsizei) \
    X(void, FramebufferRenderbuffer, GLenum, GLenum, GLenum, GLuint) \
    X(void, GenQueries, GLsizei, GLuint*) \
    X(void, DeleteQueries, GLsizei, const GLuint*) \
    X(void, BeginQuery, GLenum, GLuint) \
    X(void, EndQuery, GLenum) \
    X(void, GetQueryObjectiv, GLuint, GLenum, GLint*) \
    X(void, GetQueryObjectui64v, GLuint, GLenum, uint64_t*)

#define GENIE_GL_DECLARE(ret, name, ...) using PFN_##name = ret(GENIE_GLAPI*)(__VA_ARGS__); extern PFN_##name name;
GENIE_GL_FUNCS(GENIE_GL_DECLARE)
#undef GENIE_GL_DECLARE

// Resolves all entry points. Returns false and names the first missing one.
bool load(std::string_view& missing);

} // namespace genie::gl
