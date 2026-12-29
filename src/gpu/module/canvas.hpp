#pragma once

#include "gpu/device.hpp"
#include "gpu/module/gl.hpp"
#include "gpu/module/shaders.hpp"
#include "gpu/module/textures.hpp"
#include "paint/curves.hpp"
#include "paint/shapes.hpp"

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace minnow::gpu {

// A picture as OpenGL sees it.
class GlPicture : public Picture {
  public:
    int width() const noexcept override { return width_; }
    int height() const noexcept override { return height_; }
    GLuint texture() const noexcept { return texture_.get(); }
    GLuint framebuffer() const noexcept { return framebuffer_.get(); }
    // Everything drawn so far must be visible to other programs.
    virtual void finish() = 0;

  protected:
    int width_ = 0, height_ = 0;
    Texture texture_;
    Framebuffer framebuffer_;
};

class GlShader : public Shader {
  public:
    struct Uniform {
        std::string name;
        GLint place;
        bool color;
    };
    std::span<const Declared> inputs() const noexcept override { return declared_; }

  private:
    friend class GlCanvas;
    Program program_;
    GLint place_ = -1, kind_ = -1, values_ = -1, size_ = -1;
    std::vector<Declared> declared_;
    std::vector<GLint> places_; // of the inputs, in the same order
};

// Turns each call into rectangles for the main shader, one for every damaged area
// that a shape touches. What the shader needs to know goes into the array
// `values`, see shaders.hpp.
class GlCanvas final : public Canvas {
  public:
    explicit GlCanvas(const DeviceOptions &options) noexcept
        : textures_(options.texture_limit), shader_size_(options.shader_size) {}
    // Sets up what never changes. Must be called first.
    Result<void> prepare();
    // Fills in a shader made from the source of a user.
    Result<void> compile(GlShader &shader, std::string_view source, std::string_view name) const;

    // Set by the device: whether the GPU is still there.
    bool (*still_there)(const void *device) noexcept = nullptr;
    const void *device = nullptr;

    Result<void> begin(Picture &target, std::span<const paint::Area> damage) override;
    Result<void> begin(const paint::Pixels &target, std::span<const paint::Area> damage) override;
    Result<void> end() override;
    void cancel() noexcept override;
    void copy(const Picture &from, std::span<const paint::Area> areas) override;

    void push_clip(const paint::Rect &rect, const paint::Corners &corners) override;
    void push_opacity(const paint::Rect &bounds, float opacity) override;
    void pop() override;
    paint::Area visible() const override;
    void clear(const paint::Area &area, paint::Color color) override;
    void box(const paint::Rect &rect, const paint::Corners &corners,
             const paint::Fill &fill) override;
    void border(const paint::Rect &rect, const paint::Corners &corners,
                const paint::Border &border) override;
    void shadow(const paint::Rect &rect, const paint::Corners &corners,
                const paint::Shadow &shadow) override;
    void glyphs(std::span<const paint::PlacedGlyph> glyphs, paint::Color color) override;
    void image(const paint::Image &image, const paint::Rect &rect, const paint::Corners &corners,
               float opacity, const paint::Color *tint) override;
    void line(std::span<const paint::Point> points, float width, paint::Color color) override;
    void area_below(std::span<const paint::Point> points, float base,
                    const paint::Fill &fill) override;
    void arc(paint::Point center, float radius, float width, float from, float sweep,
             bool round_ends, paint::Color color) override;

    void shader(const paint::Rect &rect, const paint::Corners &corners, const Shader &shader,
                std::span<const Input> inputs, float opacity) override;
    void blur(const paint::Rect &rect, const paint::Corners &corners, float deviation) override;
    void picture(const Picture &picture, const paint::Rect &rect, const paint::Corners &corners,
                 float opacity) override;

    // Goes on with the current frame after something else has used OpenGL.
    void bind_target() const;
    // Notes the errors of this frame, before something else asks OpenGL for its own.
    void note_errors() noexcept;

    std::size_t memory() const noexcept;
    void trim() noexcept;
    // Frees everything while there still is a context.
    void shut_down() noexcept;

  private:
    // Everything that push and pop change.
    struct State {
        paint::Area bounds{};       // nothing outside is visible
        GLuint framebuffer = 0;     // the picture or a layer
        paint::Area area{};         // which part of the picture that is
        int width = 0, height = 0;  // of the texture, which may be larger
        std::size_t first_clip = 0; // earlier ones apply to the finished group
        std::size_t clips = 0;
        int level = 255; // of the group
        bool group = false;
    };
    struct Corner {
        float x, y, u, v;
    };
    // What to draw with the main shader.
    struct Drawing {
        Shape shape = Shape::everything;
        Source source = Source::color;
        bool tinted = false;
        GLuint mask = 0, picture = 0;
    };

    Result<void> start(int width, int height, std::span<const paint::Area> damage);
    void begin_group(int level);
    template <class Use> void each_part(const paint::Area &area, const Use &use) const;
    void add_rectangle(const paint::Area &area, float u, float v);
    // Adds a rectangle for each damaged part of the area. The pixel at the top left
    // of the area reads the texture at (u, v).
    void add_parts(const paint::Area &area, float u = 0, float v = 0);
    // Draws the rectangles collected so far, and forgets them.
    void draw(const Drawing &drawing);
    // The same, but what was there before does not shine through.
    void replace(const Drawing &drawing);
    int send_clips(const paint::Area &area);
    void draw_corners();

    void set(int place, float a, float b = 0, float c = 0, float d = 0) noexcept;
    void set_box(int place, const paint::RoundedBox &box) noexcept;
    void set_color(std::uint32_t premultiplied) noexcept;
    // Prepares the values for a fill. False if there is nothing to draw.
    bool set_fill(const paint::Fill &fill, const paint::Sides &sides, Drawing &drawing);
    void draw_curve(paint::Curve &curve, Drawing drawing);
    void draw_picture(GLuint texture, int x, int y, int width, int height, const paint::Rect &rect,
                      const paint::Corners &corners, float opacity, const paint::Color *tint);

    Program main_, blur_;
    struct Places {
        GLint place = -1, kind = -1, values = -1;
    } main_places_, blur_places_;
    Textures textures_;
    double shader_size_;

    std::vector<paint::Area> damage_;
    State state_;
    std::vector<State> states_;
    std::vector<paint::RoundedBox> clips_;
    std::vector<Surface> layers_;
    std::size_t layers_open_ = 0, layers_used_ = 0;
    std::vector<Corner> corners_;
    float values_[value::count][4] = {};
    int values_used_ = 0;

    GlPicture *target_ = nullptr;
    // For pictures in ordinary memory.
    paint::Pixels pixels_{};
    Surface copy_;

    // Of this frame, for end().
    std::string problem_;
    GLenum error_ = GL_NO_ERROR;

    std::vector<paint::GradientPart> parts_;
    std::vector<std::uint8_t> mask_;
    std::vector<std::uint32_t> sums_;
};

} // namespace minnow::gpu
