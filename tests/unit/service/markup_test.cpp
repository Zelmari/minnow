#include "service/markup.hpp"

#include "base/utf8.hpp"

#include <algorithm>
#include <chrono>
#include <gtest/gtest.h>
#include <random>
#include <string>

namespace minnow {
namespace {

constexpr std::size_t limit = 4096;

// The text with its marks, such as "a [b:one] [2:two](https://x)", where b, i
// and u are styles.
std::string show(std::string_view markup, std::size_t most = limit) {
    const auto [text, marks, links] = read_markup(markup, most);
    std::string result;
    std::size_t end = 0;
    for (const auto &mark : marks) {
        result += text.substr(end, mark.begin - end) + "[";
        result += (mark.style & MarkedText::bold) != 0 ? "b" : "";
        result += (mark.style & MarkedText::italic) != 0 ? "i" : "";
        result += (mark.style & MarkedText::underline) != 0 ? "u" : "";
        result += ":" + text.substr(mark.begin, mark.end - std::size_t{mark.begin}) + "]";
        if (mark.link != 0) {
            result += "(" + links.at(mark.link - std::size_t{1}) + ")";
        }
        end = mark.end;
    }
    return result + text.substr(end);
}

TEST(Markup, ReadsStylesAndLinks) {
    EXPECT_EQ(show("one <b>two</b> three"), "one [b:two] three");
    EXPECT_EQ(show("<b>a<i>b</i></b><u>c</u>"), "[b:a][bi:b][u:c]");
    EXPECT_EQ(show("<B class=\"x\">a</B>"), "[b:a]");
    EXPECT_EQ(show("<a href=\"https://x.org/?a=1&amp;b=2\">x</a>y"),
              "[:x](https://x.org/?a=1&b=2)y");
    EXPECT_EQ(show("<a title='>' href='mailto:me'><b>x</b></a>"), "[b:x](mailto:me)");
    EXPECT_EQ(show("<a class=big href=https://x>x</a>"), "[:x](https://x)");
    // The same address is kept once.
    EXPECT_EQ(read_markup("<a href='http:a'>1</a> <a href='http:a'>2</a>", limit).links.size(), 1U);
}

TEST(Markup, SurvivesWrongOrder) {
    EXPECT_EQ(show("<b>a<i>b</b>c</i>d"), "[b:a][bi:b][i:c]d");
    EXPECT_EQ(show("</b>a</i></a>b"), "ab");
    EXPECT_EQ(show("<b><b>a</b>b</b>c"), "[b:ab]c");
    EXPECT_EQ(show("a<b>b"), "a[b:b]");
    EXPECT_EQ(show("<b></b><i></i>"), "");
    EXPECT_EQ(show("<a href='http:a'>1<a href='http:b'>2</a>3"), "[:1](http:a)[:2](http:b)3");
}

TEST(Markup, LeavesOtherTextAlone) {
    for (const std::string text : {"1 < 2 & 3 > 2",
                                   "if (a<b && c>d)",
                                   "a <b and c> d",
                                   "<b =x>",
                                   "<",
                                   "<b",
                                   "<a href=\"x",
                                   "a <",
                                   "&",
                                   "&amp",
                                   "&;",
                                   "&#;",
                                   "&#x;",
                                   "&#12a;",
                                   "&unknown;",
                                   "&#99999999999;",
                                   "<script>x</script>",
                                   "<body>",
                                   "<bold>x</bold>",
                                   "<3",
                                   "</>",
                                   "<>",
                                   "a<b\"c>",
                                   "<font color='red'>x</font>"}) {
        EXPECT_EQ(show(text), text);
    }
}

TEST(Markup, ReadsCharactersWithNames) {
    EXPECT_EQ(show("&lt;b&gt;x&lt;/b&gt; &amp;amp; &quot;&apos;&#39;&#x27;"),
              "<b>x</b> &amp; \"'''");
    EXPECT_EQ(show("&#8364;&#x1F600;"), "€😀");
    // Not characters, or none that can be shown.
    EXPECT_EQ(show("a&#0;&#xD800;&#x110000;b"), "a\ufffd\ufffd\ufffdb");
    EXPECT_EQ(show("a&#x1b;[1m&#10;b"), "a [1m\nb");
}

TEST(Markup, TurnsPicturesAndBreaksIntoText) {
    EXPECT_EQ(show("a<br>b<br/>c<BR />d"), "a\nb\nc\nd");
    EXPECT_EQ(show("<img src=\"/x.png\" alt=\"a &lt;b&gt; cat\"/>!"), "a <b> cat!");
    EXPECT_EQ(show("<b><img src='x'></b>y"), "y");
    EXPECT_EQ(show("\n a \n b \n\n"), "a \n b");
    EXPECT_EQ(show("<b> a </b> \n"), "[b:a]");
}

TEST(Markup, OnlyLinksToSafePlaces) {
    for (const std::string address :
         {"javascript:alert(1)", "data:text/html,x", "x", "", "-https://x", " https://x",
          "memory:1", "smb://x", "file:///home/x.desktop", "FILE:/x"}) {
        EXPECT_EQ(show("<a href=\"" + address + "\">x</a>"), "x") << address;
    }
    EXPECT_EQ(show("<a href=\"HTTPS://x\">x</a>"), "[:x](HTTPS://x)");
    EXPECT_EQ(show("<a href=\"mailto:a@b\">x</a>"), "[:x](mailto:a@b)");
    // Text that hides where a link leads cannot get control characters in.
    EXPECT_EQ(show("<a href=\"https://x&#10;y\">x</a>"), "[:x](https://x%20y)");
    const auto address = "https:" + std::string(MarkedText::max_link - 6, 'x');
    EXPECT_EQ(read_markup("<a href='" + address + "'>x</a>", limit).links.size(), 1U);
    EXPECT_EQ(read_markup("<a href='" + address + "x'>x</a>", limit).links.size(), 0U);
}

TEST(Markup, ShowsWhereLinksLead) {
    const auto link = [](const std::string &address) {
        const auto links = read_markup("<a href=\"" + address + "\">x</a>", limit).links;
        return links.empty() ? "none" : links[0];
    };
    // Shown as it is, this would read https://bank.com/login/evil.com@
    EXPECT_EQ(link("https://\u202E@moc.live/nigol/moc.knab"),
              "https://%E2%80%AE@moc.live/nigol/moc.knab");
    EXPECT_EQ(link("https://x.org/&#x202E;a?\u2066b#\u200Bc\U000E0041\u061C"),
              "https://x.org/%E2%80%AEa?%E2%81%A6b#%E2%80%8Bc%F3%A0%81%81%D8%9C");
    // A Cyrillic letter, also after unusual slashes.
    EXPECT_EQ(link("https://b\u0430nk.com/"), "https://b%D0%B0nk.com/");
    EXPECT_EQ(link("https:/\\/b\u0430nk.com\\\u0430"), "https:/\\/b%D0%B0nk.com\\\u0430");
    EXPECT_EQ(link("https:b\u0430nk.com"), "https:b%D0%B0nk.com");
    EXPECT_EQ(link("https://bank.com   @evil.example"), "https://bank.com%20%20%20@evil.example");
    EXPECT_EQ(link("mailto:\u0430nna@x.org?subject=\u0430"),
              "mailto:%D0%B0nna@x.org?subject=\u0430");
    // The rest of an address may have any letters.
    EXPECT_EQ(link("https://x.org/stra\u00dfe/\u043c\u0438\u0440 a"),
              "https://x.org/stra\u00dfe/\u043c\u0438\u0440 a");
    EXPECT_EQ(link("https://"), "https://");
    // It has to fit after that.
    std::string longer = "https://";
    while (longer.size() + 2 <= MarkedText::max_link) {
        longer += "\u0430";
    }
    EXPECT_EQ(link(longer), "none");
}

TEST(Markup, HasLimits) {
    EXPECT_EQ(show("abcdef", 3), "abc");
    EXPECT_EQ(show("ab€", 4), "ab");
    EXPECT_EQ(show("ab&#8364;c", 4), "ab");
    EXPECT_EQ(show("<b>ab</b>cd", 3), "[b:ab]c");
    EXPECT_EQ(read_markup(std::string(10'000'000, 'x'), limit).text.size(), limit);

    std::string many;
    for (int i = 0; i < 1000; ++i) {
        many += "<a href='http:" + std::to_string(i) + "'>x</a>y";
    }
    const auto result = read_markup(many, limit);
    EXPECT_EQ(result.marks.size(), MarkedText::max_marks);
    EXPECT_LE(result.links.size(), MarkedText::max_marks);
    EXPECT_GT(result.text.size(), 2 * MarkedText::max_marks);
}

TEST(Markup, IsNotSlowOnPurpose) {
    // Each of these looks like the start of something that never ends.
    using namespace std::chrono_literals;
    for (const std::string part : {"<b ", "<a \"", "<a href='", "&#", "<img alt=\"&", "<b \"'"}) {
        std::string text;
        while (text.size() < 1'000'000) {
            text += part;
        }
        const auto start = std::chrono::steady_clock::now();
        read_markup(text, limit);
        EXPECT_LT(std::chrono::steady_clock::now() - start, 5s) << part;
    }
}

TEST(Markup, SurvivesNonsense) {
    // NOLINTNEXTLINE(cert-msc32-c,cert-msc51-cpp): a failure must be repeatable
    std::mt19937 random(1);
    const std::vector<std::string> parts = {
        "<",    ">",         "/",     "b",    "i",    "a",        " ",
        "\n",   "=",         "\"",    "'",    "&",    "#",        ";",
        "x",    "href",      "http:", "<b>",  "</b>", "<a ",      "</a>",
        "<br>", "<img alt=", "amp",   "39",   "\xff", "\xe2\x82", "€",
        "\0",   "&#x80;",    "<u>",   "</u>", "</i>", "<i>",      "href='http:x'>"};
    for (int round = 0; round < 20000; ++round) {
        std::string text;
        for (auto count = random() % 40; count > 0; --count) {
            text += parts[random() % parts.size()];
        }
        const std::size_t most = random() % 64;
        const auto result = read_markup(text, most);
        ASSERT_LE(result.text.size(), most);
        // Valid, and without control characters.
        ASSERT_EQ(result.text, clean_text(result.text, limit)) << text;
        std::size_t end = 0;
        for (const auto &mark : result.marks) {
            ASSERT_LE(end, mark.begin) << text;
            ASSERT_LT(mark.begin, mark.end) << text;
            ASSERT_LE(mark.link, result.links.size()) << text;
            ASSERT_TRUE(mark.style != 0 || mark.link != 0) << text;
            end = mark.end;
        }
        ASSERT_LE(end, result.text.size()) << text;
        for (const auto &link : result.links) {
            ASSERT_TRUE(link.starts_with("http:")) << text;
        }
    }
}

} // namespace
} // namespace minnow
