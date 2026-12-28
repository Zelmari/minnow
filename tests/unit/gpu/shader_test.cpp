#include "devices.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

namespace minnow::gpu {
namespace {

using namespace paint;
using test::Picture;

class ShaderTest : public GpuTest {
  protected:
    std::unique_ptr<Shader> compile(std::string_view source) {
        auto compiled = device->compile(source, "wave.glsl");
        EXPECT_TRUE(compiled) << compiled.error().message;
        return compiled ? std::move(*compiled) : nullptr;
    }
    std::string mistake(std::string_view source) {
        const auto compiled = device->compile(source, "wave.glsl");
        return compiled ? "it worked" : compiled.error().message;
    }
    // On a gray background of 40x30.
    Picture fill(const Shader &shader, const std::vector<Input> &inputs,
                 const Rect &rect = {0, 0, 40, 30}, const Corners &corners = {},
                 float opacity = 1) {
        return draw(40, 30, [&](Canvas &canvas) {
            canvas.clear({0, 0, 40, 30}, {100, 100, 100});
            canvas.shader(rect, corners, shader, inputs, opacity);
        });
    }
    void expect_one_color(std::string_view source, std::uint32_t color,
                          const std::vector<Input> &inputs = {}) {
        const auto shader = compile(source);
        ASSERT_TRUE(shader);
        const Picture picture = fill(*shader, inputs);
        EXPECT_TRUE(test::same_picture("gpu/one-color", picture, Picture(40, 30, color)));
    }
};

TEST_P(ShaderTest, KnowsPositionAndSize) {
    const auto shader = compile("vec4 color(vec2 position) {\n"
                                "    return vec4(position / size, size.x / 255.0, 1);\n"
                                "}");
    ASSERT_TRUE(shader);
    EXPECT_TRUE(shader->inputs().empty());
    const Picture picture = fill(*shader, {}, {10, 5, 20, 10});
    Picture expected(40, 30, 0xff646464);
    for (int y = 0; y < 10; y++) {
        for (int x = 0; x < 20; x++) {
            const auto level = [](int at, int size) {
                return static_cast<std::uint32_t>((at + 0.5) / size * 255 + 0.5);
            };
            expected.at(10 + x, 5 + y) = 0xff000000 | level(x, 20) << 16 | level(y, 10) << 8 | 20;
        }
    }
    EXPECT_TRUE(test::same_picture("gpu/shader-position", picture, expected));
}

TEST_P(ShaderTest, TakesNumbersAndColors) {
    const auto shader = compile("uniform float strength;\n"
                                "uniform vec4 tint;\n"
                                "uniform float unused;\n"
                                "vec4 color(vec2 position) { return tint * strength; }");
    ASSERT_TRUE(shader);
    std::vector<Shader::Declared> inputs(shader->inputs().begin(), shader->inputs().end());
    std::ranges::sort(inputs, {}, &Shader::Declared::name);
    EXPECT_EQ(inputs, (std::vector<Shader::Declared>{{"strength", false}, {"tint", true}}));

    const std::vector<Input> values = {
        {"strength", 0.5F}, {"tint", Color{200, 100, 50, 255}}, {"unknown", 3.0F}};
    // Half of the color, half as opaque, over gray.
    const Picture picture = fill(*shader, values);
    EXPECT_TRUE(test::same_picture("gpu/shader-inputs", picture, Picture(40, 30, 0xff644b3f)));

    const std::uint32_t background = 0xff646464;
    const float nan = std::numeric_limits<float>::quiet_NaN();
    for (const std::vector<Input> &strange :
         std::vector<std::vector<Input>>{{},
                                         {{"strength", 1.0F}},
                                         {{"strength", Color{255, 255, 255, 255}}, {"tint", 1.0F}},
                                         {{"strength", nan}, {"tint", Color{200, 100, 50, 255}}}}) {
        EXPECT_EQ(fill(*shader, strange).pixels, Picture(40, 30, background).pixels);
    }
}

TEST_P(ShaderTest, IsClippedAndFaded) {
    const auto shader = compile("vec4 color(vec2 position) { return vec4(0, 0, 1, 1); }");
    ASSERT_TRUE(shader);
    const Rect rect{3.5F, 2.25F, 30, 24};
    const Corners corners{9, 0, 14, 5};
    const auto paint = [&](Canvas &canvas, bool with_shader) {
        canvas.clear({0, 0, 40, 30}, {100, 100, 100});
        canvas.push_clip({0, 4.5F, 31.5F, 40}, {8, 8, 8, 8});
        canvas.push_opacity({5, 0, 40, 30}, 0.75F);
        if (with_shader) {
            canvas.shader(rect, corners, *shader, {}, 0.5F);
        } else {
            canvas.box(rect, corners, {.kind = Fill::Kind::solid, .color = {0, 0, 255, 128}});
        }
        canvas.pop();
        canvas.pop();
    };
    EXPECT_TRUE(test::same_picture("gpu/shader-clipped",
                                   draw(40, 30, [&](Canvas &canvas) { paint(canvas, true); }),
                                   draw(40, 30, [&](Canvas &canvas) { paint(canvas, false); })));
}

TEST_P(ShaderTest, StrangeResultsStayInside) {
    expect_one_color("vec4 color(vec2 p) { return vec4(9.0, -3.0, 0.0, 7.0); }", 0xffff0000);
    expect_one_color("vec4 color(vec2 p) { return vec4(0.0 / (p.x - p.x)); }", 0xff646464);
    expect_one_color("vec4 color(vec2 p) { return vec4(sqrt(-p.x)); }", 0xff646464);
}

// Everything that Minnow adds around the source uses other names.
TEST_P(ShaderTest, LeavesNamesToTheUser) {
    expect_one_color("uniform float box, values, place, kind;\n"
                     "float corner(float ellipse) { return ellipse; }\n"
                     "float clips(vec2 half_plane) { return half_plane.x * 0.0; }\n"
                     "vec4 color(vec2 result) {\n"
                     "    float covered = clips(result);\n"
                     "    return vec4(box + values, place, corner(kind) + covered, 1);\n"
                     "}",
                     0xffff80ff,
                     {{"box", 0.5F}, {"values", 0.5F}, {"place", 0.502F}, {"kind", 1.0F}});
}

// Short names are common in shaders, and Minnow's own part has them as well.
TEST_P(ShaderTest, CanHaveMacrosWithAnyName) {
    expect_one_color(
        "#define a 1.0\n#define b 0.0\n#define p position\n#define x 0.0\n"
        "#define xy 0.0\n#define n 0.0\n#define covered 0.0\n#define result 0.0\n"
        "#define sides 0.0\n#define box 0.0\n#define values 0.0\n"
        "vec4 color(vec2 position) { return p[0] < 0.0 ? vec4(x) : vec4(a, b, a, a); }",
        0xffff00ff);
}

// Shaders from elsewhere often begin with one of these lines.
TEST_P(ShaderTest, CanChooseItsPrecision) {
    for (const std::string line : {"precision mediump float;\n", "precision highp float;\n",
                                   "precision lowp float;\n", "precision mediump int;\n"}) {
        expect_one_color(line + "vec4 color(vec2 p) { return vec4(1); }", 0xffffffff);
    }
}

TEST_P(ShaderTest, CanEndWithABackslash) {
    expect_one_color("vec4 color(vec2 p) { return vec4(1); } // the end \\", 0xffffffff);
}

TEST_P(ShaderTest, SaysWhereAMistakeIs) {
    const std::string wrong_word = mistake("uniform float a;\n"
                                           "vec4 color(vec2 position) {\n"
                                           "    return vec4(colour);\n"
                                           "}");
    EXPECT_TRUE(wrong_word.starts_with("wave.glsl:3: ")) << wrong_word;
    EXPECT_TRUE(wrong_word.contains("colour")) << wrong_word;
    EXPECT_FALSE(wrong_word.contains("minnow_")) << wrong_word;

    for (const char *source : {"", "}", "vec4 color(vec2 position) {", "\0", "\xff\xfe",
                               "vec4 colour(vec2 position) { return vec4(1); }",
                               "void main() {}\nvec4 color(vec2 position) { return vec4(1); }"}) {
        const std::string message = mistake(source);
        EXPECT_TRUE(message.starts_with("wave.glsl:")) << message;
    }
    // Those that only show after the end.
    const std::string no_color =
        "wave.glsl: a shader needs the function vec4 color(vec2 position), and no main()";
    EXPECT_EQ(mistake("uniform float a;\n"), no_color);
    EXPECT_EQ(mistake("vec3 color(vec2 p) {\n    return vec3(1);\n}\n"), no_color);
    EXPECT_EQ(mistake("vec4 color(vec2 p) { return vec4(1); }\nvoid main() {}\n"), no_color);
    EXPECT_EQ(mistake("vec4 color(vec2 p) {\n    if (p.x > 0.0) {\n    return vec4(1);\n}\n\n"),
              "wave.glsl:4: something is missing at the end, such as a bracket");
    const std::string comment = mistake("vec4 color(vec2 p) {\n/* return vec4(1);\n}");
    EXPECT_TRUE(comment.starts_with("wave.glsl:3: ")) << comment;
    EXPECT_EQ(mistake("#version 300 es\nvec4 color(vec2 position) { return vec4(1); }"),
              "wave.glsl: leave out the #version line");
    EXPECT_EQ(mistake("uniform vec3 place;\nvec4 color(vec2 p) { return vec4(place, 1); }"),
              "wave.glsl: the input place must be a float for a number or a vec4 for a color");
    EXPECT_EQ(mistake("uniform float a[3];\nvec4 color(vec2 p) { return vec4(a[int(p.x)]); }"),
              "wave.glsl: the input a[0] must be a float for a number or a vec4 for a color");
    // A texture would show what was drawn last, perhaps in another window.
    for (const std::string texture : {"picture", "minnow_picture"}) {
        EXPECT_EQ(mistake("uniform sampler2D " + texture +
                          ";\nvec4 color(vec2 p) { return texture(" + texture + ", p); }"),
                  "wave.glsl: the input " + texture +
                      " must be a float for a number or a vec4 for a color");
    }
    EXPECT_EQ(mistake("uniform block { float a; };\nvec4 color(vec2 p) { return vec4(a); }"),
              "wave.glsl: inputs cannot be in a block");
    EXPECT_EQ(mistake(std::string(100'000, ' ')), "wave.glsl is too large for a shader");
    // None of that has an effect on what comes later.
    expect_one_color("vec4 color(vec2 position) { return vec4(1); }", 0xffffffff);
    EXPECT_EQ(device->objects(), 0);
}

// A few lines that become so many that the driver would need minutes.
TEST_P(ShaderTest, MacrosCannotBlockEverything) {
    const auto doubling = [](int levels) {
        std::string source = "#define A0(x) sin(x*1.1)+cos(x)\n";
        for (int i = 1; i <= levels; i++) {
            const std::string n = std::to_string(i), m = std::to_string(i - 1);
            source += "#define A" + n + "(x) A" + m + "(x+0.1) + \\\n A" + m + "(x+0.2)\n";
        }
        return source + "vec4 color(vec2 p) { return vec4(A" + std::to_string(levels) + "(p.x)); }";
    };
    const std::string refused =
        "wave.glsl is too large for a shader once macros and functions are where they are used";
    EXPECT_TRUE(compile(doubling(5)));
    EXPECT_EQ(mistake(doubling(40)), refused);

    // Inside of each other without other macros.
    std::string nested = "p.x";
    for (int i = 0; i < 40; i++) {
        nested = "D(" + nested + ")";
    }
    const std::string end = "\nvec4 color(vec2 p) { return vec4(" + nested + "); }";
    EXPECT_EQ(mistake("#define D(x) (x+x)" + end), refused);
    EXPECT_TRUE(compile("#define D(x) (x + 0.1) // (x+x)" + end));
    EXPECT_EQ(
        mistake("vec4 color(vec2 p) { return vec4(" + std::string(30'000, '(')),
        "wave.glsl is too large for a shader once macros and functions are where they are used");

    // Handed on to another one.
    EXPECT_EQ(mistake("#define G(x) sin(x)+cos(x)+sin(x)+cos(x)+sin(x)+cos(x)+sin(x)+cos(x)\n"
                      "#define F(f) f(f(f(f(f(f(f(f(p.x))))))))\n"
                      "vec4 color(vec2 p) { return vec4(F(G)); }"),
              refused);
    // Inside of each other.
    std::string more = "#define A B", many = "\n#define B A";
    for (int i = 0; i < 3000; i++) {
        more += "+p.x";
        many += i % 10 == 0 ? "+A" : "";
    }
    EXPECT_EQ(mistake(more + many + "\nvec4 color(vec2 p) { return vec4(A+B); }"), refused);
    EXPECT_TRUE(compile("#define sin(x) sin(x)\nvec4 color(vec2 p) { return vec4(sin(p.x)); }"));

    // Odd ones are left to the driver.
    for (const char *odd : {"#define", "#define A(", "#define A(x", "#define A A\nA", "/*", "\\",
                            "#define A(x) x\nA(", "#define A()\nA()", "#"}) {
        EXPECT_TRUE(mistake(odd).starts_with("wave.glsl:")) << odd;
    }
}

// Drivers put the body of a function wherever it is called.
TEST_P(ShaderTest, FunctionsCannotBlockEverything) {
    const auto doubling = [](int levels) {
        std::string source = "float f0(float x) { return sin(x); }\n";
        for (int i = 1; i <= levels; i++) {
            const std::string call = "f" + std::to_string(i - 1);
            source += "float f" + std::to_string(i) + "(float x) { return " + call + "(x) + " +
                      call + "(x + 1.1); }\n";
        }
        return source + "vec4 color(vec2 p) { return vec4(f" + std::to_string(levels) + "(p.x)); }";
    };
    EXPECT_TRUE(compile(doubling(8)));
    EXPECT_EQ(mistake(doubling(40)),
              "wave.glsl is too large for a shader once macros and functions are where they are "
              "used");
    // Many that are only called once are no problem.
    std::string chain = "float f0(float x) { return x; }\n";
    for (int i = 1; i < 300; i++) {
        chain += "float f" + std::to_string(i) + "(float x) { return f" + std::to_string(i - 1) +
                 "(x) * 0.99 + 0.01; }\n";
    }
    EXPECT_TRUE(compile(chain + "vec4 color(vec2 p) { return vec4(f299(p.x)); }"));
}

MINNOW_ON_EVERY_DEVICE(ShaderTest);

} // namespace
} // namespace minnow::gpu
