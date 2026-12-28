#include "gpu/module/gl.hpp"

#include "gpu/module/shaders.hpp"

namespace minnow::gpu {
namespace {

ShaderPart compile(GLenum kind, std::initializer_list<const char *> pieces, std::string &problem) {
    ShaderPart part(glCreateShader(kind));
    glShaderSource(part.get(), static_cast<GLsizei>(pieces.size()), std::data(pieces), nullptr);
    glCompileShader(part.get());
    GLint worked = 0, length = 0;
    glGetShaderiv(part.get(), GL_COMPILE_STATUS, &worked);
    if (worked == GL_FALSE) {
        glGetShaderiv(part.get(), GL_INFO_LOG_LENGTH, &length);
        problem.resize(static_cast<std::size_t>(length));
        glGetShaderInfoLog(part.get(), length, &length, problem.data());
        problem.resize(static_cast<std::size_t>(length));
        return {};
    }
    return part;
}

} // namespace

GLenum first_error() noexcept {
    const GLenum first = glGetError();
    // A lost GPU may report one forever.
    for (int i = 0; i < 16 && glGetError() != GL_NO_ERROR; i++) {
    }
    return first;
}

Texture make_texture(GLint filter) noexcept {
    GLuint name = 0;
    glGenTextures(1, &name);
    glBindTexture(GL_TEXTURE_2D, name);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    return Texture(name);
}

Framebuffer make_framebuffer(const Texture &texture) noexcept {
    GLuint name = 0;
    glGenFramebuffers(1, &name);
    glBindFramebuffer(GL_FRAMEBUFFER, name);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture.get(), 0);
    return Framebuffer(name);
}

Surface make_surface(int width, int height, GLint filter) noexcept {
    Surface surface{make_texture(filter), {}, width, height};
    glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, width, height);
    surface.framebuffer = make_framebuffer(surface.texture);
    return surface;
}

Program make_program(std::initializer_list<const char *> fragment, std::string &problem) {
    const ShaderPart front = compile(GL_VERTEX_SHADER, {vertex_shader}, problem);
    const ShaderPart back = compile(GL_FRAGMENT_SHADER, fragment, problem);
    if (!front || !back) {
        return {};
    }
    Program program(glCreateProgram());
    glAttachShader(program.get(), front.get());
    glAttachShader(program.get(), back.get());
    glLinkProgram(program.get());
    GLint worked = 0, length = 0;
    glGetProgramiv(program.get(), GL_LINK_STATUS, &worked);
    if (worked == GL_FALSE) {
        glGetProgramiv(program.get(), GL_INFO_LOG_LENGTH, &length);
        problem.resize(static_cast<std::size_t>(length));
        glGetProgramInfoLog(program.get(), length, &length, problem.data());
        problem.resize(static_cast<std::size_t>(length));
        return {};
    }
    return program;
}

} // namespace minnow::gpu
