#pragma once

#include <GLES3/gl3.h>
#include <initializer_list>
#include <string>
#include <utility>

namespace minnow::gpu {

// Owns an OpenGL object. The context is always current.
template <auto destroy> class Object {
  public:
    Object() noexcept = default;
    explicit Object(GLuint name) noexcept : name_(name) {}
    Object(Object &&other) noexcept : name_(std::exchange(other.name_, 0)) {}
    Object &operator=(Object &&other) noexcept {
        std::swap(name_, other.name_);
        return *this;
    }
    ~Object() {
        if (name_ != 0) {
            destroy(name_);
        }
    }
    GLuint get() const noexcept { return name_; }
    explicit operator bool() const noexcept { return name_ != 0; }

  private:
    GLuint name_ = 0;
};

inline void destroy_texture(GLuint name) noexcept {
    glDeleteTextures(1, &name);
}
inline void destroy_framebuffer(GLuint name) noexcept {
    glDeleteFramebuffers(1, &name);
}
inline void destroy_program(GLuint name) noexcept {
    glDeleteProgram(name);
}
inline void destroy_shader(GLuint name) noexcept {
    glDeleteShader(name);
}
using Texture = Object<destroy_texture>;
using Framebuffer = Object<destroy_framebuffer>;
using Program = Object<destroy_program>;
using ShaderPart = Object<destroy_shader>;

// OpenGL collects them until somebody asks.
GLenum first_error() noexcept;

// A texture that is read pixel by pixel. It stays bound.
Texture make_texture(GLint filter = GL_NEAREST) noexcept;

// To draw into this texture. It stays bound.
Framebuffer make_framebuffer(const Texture &texture) noexcept;

// A texture to draw into, made by us.
struct Surface {
    Texture texture;
    Framebuffer framebuffer;
    int width = 0, height = 0;
};
Surface make_surface(int width, int height, GLint filter = GL_NEAREST) noexcept;

// Compiles a program from the pieces of its fragment shader. If that fails, the
// result is empty and the messages of the driver are in `problem`.
Program make_program(std::initializer_list<const char *> fragment, std::string &problem);

} // namespace minnow::gpu
