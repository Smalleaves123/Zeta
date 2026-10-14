#include "zeta/status/status_builder.h"
#include "zeta/status/status_macros.h"

#include <catch2/catch_test_macros.hpp>

#include <memory>
#include <string>
#include <utility>

namespace {

zeta::Status AlwaysFail() {
    return zeta::NotFoundError("config");
}

zeta::StatusOr<int> ParseNumber(bool ok) {
    if (!ok) return zeta::InvalidArgumentError("bad number");
    return 7;
}

zeta::Status MacroReturnIfErrorPlain(bool ok) {
    if (ok) return zeta::OkStatus();
    ZETA_RETURN_IF_ERROR(AlwaysFail());
    return zeta::OkStatus();
}

zeta::Status MacroReturnIfErrorAnnotated(bool ok) {
    if (ok) return zeta::OkStatus();
    ZETA_RETURN_IF_ERROR(AlwaysFail()) << "while loading startup settings";
    return zeta::OkStatus();
}

zeta::StatusOr<int> MacroAssignOrReturn(bool ok) {
    ZETA_ASSIGN_OR_RETURN(auto value, ParseNumber(ok));
    return value + 1;
}

zeta::StatusOr<std::string> MacroAssignOrReturnToExisting(bool ok) {
    std::string text = "prefix";
    ZETA_ASSIGN_OR_RETURN(auto value, ParseNumber(ok));
    text += std::to_string(value);
    return text;
}

zeta::StatusOr<int> MacroReturnStatusOr(zeta::Status status, int& evaluations) {
    ZETA_RETURN_IF_ERROR(([&] { ++evaluations; return status; })());
    return 7;
}

zeta::StatusOr<int> MacroReturnStatusOrAnnotated(zeta::Status status, int& annotations) {
    ZETA_RETURN_IF_ERROR(status) << "attempt " << ++annotations;
    return 7;
}

zeta::StatusOr<void> MacroReturnVoid(bool ok) {
    ZETA_RETURN_IF_ERROR(ok ? zeta::OkStatus() : AlwaysFail()) << "void operation";
    return zeta::StatusOr<void>();
}

zeta::StatusOr<std::unique_ptr<int>> MacroReturnMoveOnly(bool ok) {
    ZETA_RETURN_IF_ERROR(ok ? zeta::OkStatus() : AlwaysFail());
    return std::make_unique<int>(42);
}

} // namespace

TEST_CASE("Status predicates identify codes", "[status][builder]") {
    REQUIRE(zeta::IsNotFound(zeta::NotFoundError("x")));
    REQUIRE(zeta::IsInvalidArgument(zeta::InvalidArgumentError("x")));
    REQUIRE(zeta::IsUnavailable(zeta::UnavailableError("x")));
    REQUIRE(!zeta::IsNotFound(zeta::InternalError("x")));
}

TEST_CASE("AppendMessage appends context", "[status][builder]") {
    auto status = zeta::AppendMessage(zeta::NotFoundError("config"), "while loading");
    REQUIRE(status.code() == zeta::StatusCode::kNotFound);
    REQUIRE(status.message() == "config: while loading");
}

TEST_CASE("AppendMessage is no-op on OK", "[status][builder]") {
    auto status = zeta::AppendMessage(zeta::OkStatus(), "ignored");
    REQUIRE(status.ok());
}

TEST_CASE("PrependMessage prepends context", "[status][builder]") {
    auto status = zeta::PrependMessage(zeta::NotFoundError("config"), "startup");
    REQUIRE(status.message() == "startup: config");
}

TEST_CASE("Annotate aliases append semantics", "[status][builder]") {
    auto status = zeta::Annotate(zeta::InternalError("write failed"), "db");
    REQUIRE(status.message() == "write failed: db");
}

TEST_CASE("StatusBuilder appends streamed text by default", "[status][builder]") {
    zeta::Status status =
        zeta::StatusBuilder(zeta::NotFoundError("config")) << "while loading " << 7;
    REQUIRE(status.code() == zeta::StatusCode::kNotFound);
    REQUIRE(status.message() == "config: while loading 7");
}

TEST_CASE("StatusBuilder can prepend", "[status][builder]") {
    zeta::Status status = zeta::StatusBuilder(zeta::NotFoundError("config"))
                              .SetPrepend()
                          << "startup";
    REQUIRE(status.message() == "startup: config");
}

TEST_CASE("StatusBuilder can customize separator", "[status][builder]") {
    zeta::Status status = zeta::StatusBuilder(zeta::NotFoundError("config"))
                              .SetSeparator(" | ")
                          << "startup";
    REQUIRE(status.message() == "config | startup");
}

TEST_CASE("StatusBuilder leaves OK untouched", "[status][builder]") {
    zeta::Status status = zeta::StatusBuilder(zeta::OkStatus()) << "ignored";
    REQUIRE(status.ok());
}

TEST_CASE("ZETA_RETURN_IF_ERROR returns plain status", "[status][macros]") {
    REQUIRE(MacroReturnIfErrorPlain(true).ok());
    auto failed = MacroReturnIfErrorPlain(false);
    REQUIRE(zeta::IsNotFound(failed));
    REQUIRE(failed.message() == "config");
}

TEST_CASE("ZETA_RETURN_IF_ERROR returns annotated status", "[status][macros]") {
    auto failed = MacroReturnIfErrorAnnotated(false);
    REQUIRE(zeta::IsNotFound(failed));
    REQUIRE(failed.message() == "config: while loading startup settings");
}

TEST_CASE("ZETA_RETURN_IF_ERROR supports StatusOr and evaluates once", "[status][macros]") {
    int evaluations = 0;
    auto success = MacroReturnStatusOr(zeta::OkStatus(), evaluations);
    REQUIRE(success.ok());
    REQUIRE(*success == 7);
    REQUIRE(evaluations == 1);
    const auto failure = zeta::NotFoundError(std::string(128, 'x'));
    auto result = MacroReturnStatusOr(failure, evaluations);
    REQUIRE_FALSE(result.ok());
    REQUIRE(result.status() == failure);
    REQUIRE(evaluations == 2);
}

TEST_CASE("ZETA_RETURN_IF_ERROR preserves StatusOr stream annotations", "[status][macros]") {
    int annotations = 0;
    auto success = MacroReturnStatusOrAnnotated(zeta::OkStatus(), annotations);
    REQUIRE(success.ok());
    REQUIRE(annotations == 0);
    auto result = MacroReturnStatusOrAnnotated(AlwaysFail(), annotations);
    REQUIRE_FALSE(result.ok());
    REQUIRE(result.status().code() == zeta::StatusCode::kNotFound);
    REQUIRE(result.status().message() == "config: attempt 1");
    REQUIRE(annotations == 1);
}

TEST_CASE("ZETA_RETURN_IF_ERROR supports void and move-only StatusOr", "[status][macros]") {
    REQUIRE(MacroReturnVoid(true).ok());
    const auto failure = MacroReturnVoid(false);
    REQUIRE_FALSE(failure.ok());
    REQUIRE(failure.status().message() == "config: void operation");
    auto move_only = MacroReturnMoveOnly(true);
    REQUIRE(move_only.ok());
    REQUIRE(**move_only == 42);
    REQUIRE(MacroReturnMoveOnly(false).status() == AlwaysFail());
}

TEST_CASE("StatusBuilder converts const and moved errors to StatusOr", "[status][builder]") {
    const zeta::StatusBuilder builder(AlwaysFail());
    const zeta::StatusOr<int> plain = builder;
    REQUIRE(plain.status() == AlwaysFail());
    zeta::StatusBuilder annotated(AlwaysFail());
    annotated.SetPrepend().SetSeparator(" | ") << "startup";
    const zeta::StatusOr<int> result = std::move(annotated);
    REQUIRE(result.status().code() == zeta::StatusCode::kNotFound);
    REQUIRE(result.status().message() == "startup | config");
}

TEST_CASE("ZETA_ASSIGN_OR_RETURN supports declaration", "[status][macros]") {
    auto result = MacroAssignOrReturn(true);
    REQUIRE(result.ok());
    REQUIRE(*result == 8);
}

TEST_CASE("ZETA_ASSIGN_OR_RETURN propagates error", "[status][macros]") {
    auto result = MacroAssignOrReturn(false);
    REQUIRE(!result.ok());
    REQUIRE(zeta::IsInvalidArgument(result.status()));
}

TEST_CASE("ZETA_ASSIGN_OR_RETURN supports local declarations", "[status][macros]") {
    auto result = MacroAssignOrReturnToExisting(true);
    REQUIRE(result.ok());
    REQUIRE(*result == "prefix7");
}
