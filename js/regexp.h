#pragma once

// Regular expressions (22.2): patterns compiled to a graph of nodes and
// matched by backtracking, as V8's Irregexp does.

#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace js {

struct RegExpProgram;

// A compiled pattern, or a SyntaxError's message.
struct CompiledRegExp {
    std::shared_ptr<RegExpProgram> program;
    std::string error;
};
CompiledRegExp compile_regexp(const std::u16string& pattern, const std::u16string& flags);

// Each capture's start and end, -1 where it didn't take part; [0] is the
// whole match.
struct RegExpMatch {
    std::vector<std::pair<long, long>> captures;
};
// Matching from exactly `start`. Throws RegExpTooComplex after too many
// steps.
std::optional<RegExpMatch> regexp_match_at(const RegExpProgram& program, const std::u16string& input, size_t start);

struct RegExpTooComplex : std::runtime_error {
    RegExpTooComplex() : std::runtime_error("Maximum regular expression backtracking exceeded") {}
};

int regexp_capture_count(const RegExpProgram& program);
// Group names by capture index (empty where unnamed); index 0 unused.
const std::vector<std::u16string>& regexp_group_names(const RegExpProgram& program);

}  // namespace js
