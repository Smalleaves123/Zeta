#include "zeta/strings/format.h"

#include <catch2/catch_test_macros.hpp>

#include <limits>
#include <string>

TEST_CASE("format: no placeholders", "[strings][format]") {
    auto s = zeta::Format("hello world");
    REQUIRE(s == "hello world");
}

TEST_CASE("format: single auto placeholder", "[strings][format]") {
    auto s = zeta::Format("hello {}", "world");
    REQUIRE(s == "hello world");
}

TEST_CASE("format: multiple auto placeholders", "[strings][format]") {
    auto s = zeta::Format("x={}, y={}", 10, 20);
    REQUIRE(s == "x=10, y=20");
}

TEST_CASE("format: mixed string and int args", "[strings][format]") {
    auto s = zeta::Format("{}: {}", "port", 8080);
    REQUIRE(s == "port: 8080");
}

TEST_CASE("format: literal braces with {{ and }}", "[strings][format]") {
    auto s = zeta::Format("{{{} }}", 42);
    REQUIRE(s == "{42 }");
}

TEST_CASE("format: positional placeholders", "[strings][format]") {
    auto s = zeta::Format("{1} {0}", "world", "hello");
    REQUIRE(s == "hello world");
}

TEST_CASE("format: malformed placeholder is literal", "[strings][format][edge]") {
    auto s = zeta::Format("a{b");
    REQUIRE(s == "a{b");
}

TEST_CASE("format: malformed placeholder does not consume auto index", "[strings][format][edge]") {
    auto s = zeta::Format("a{b {} {}", "x", "y");
    REQUIRE(s == "a{b x y");
}

TEST_CASE("format: empty format string", "[strings][format]") {
    auto s = zeta::Format("");
    REQUIRE(s == "");
}

TEST_CASE("format: format with string arg types", "[strings][format]") {
    std::string name = "Alice";
    auto s = zeta::Format("Hello, {}", name);
    REQUIRE(s == "Hello, Alice");
}

TEST_CASE("format: unavailable arguments preserve the placeholder",
          "[strings][format][edge]") {
    REQUIRE(zeta::Format("a{5}b", 1) == "a{5}b");
    REQUIRE(zeta::Format("{} {} {}", 1) == "1 {} {}");
    REQUIRE(zeta::Format("{1} {} {0} {} {}", "a", "b") == "b a a b {}");
    REQUIRE(zeta::Format("{9} {}", "a") == "{9} a");
}

TEST_CASE("format: arbitrary length indices are parsed without overflow",
          "[strings][format][edge][overflow]") {
    REQUIRE(zeta::Format("{9999999999}", 1) == "{9999999999}");
    const std::string maximum = "{" +
        std::to_string(std::numeric_limits<std::size_t>::max()) + "}";
    REQUIRE(zeta::Format(maximum, 1) == maximum);
    const std::string huge = "{" + std::string(10000, '9') + "}";
    REQUIRE(zeta::Format(huge + " {}", 1) == huge + " 1");
    const std::string padded = "{" + std::string(10000, '0') + "1}";
    REQUIRE(zeta::Format(padded, "a", "b") == "b");
}

TEST_CASE("format: malformed placeholders do not select an argument",
          "[strings][format][edge]") {
    REQUIRE(zeta::Format("{x} {-1} {1x} { {}", "a") == "{x} {-1} {1x} { a");
    REQUIRE(zeta::Format("{999999999999999999999999x} {}", "a") ==
            "{999999999999999999999999x} a");
    REQUIRE(zeta::Format("{{{5}}} {}", "a") == "{{5}} a");
}
