// The HTML spec's tokeniser, section 13.2.5. Each case is the state of
// the same name, in the spec's order. Parse errors aren't reported; each
// case does what the spec says to after one.

#include "html/tokeniser.h"

#include <algorithm>
#include <string_view>

namespace html {

namespace {

constexpr char32_t kEof = 0xFFFFFFFF;

bool is_ascii_upper_alpha(char32_t c) { return c >= 'A' && c <= 'Z'; }
bool is_ascii_lower_alpha(char32_t c) { return c >= 'a' && c <= 'z'; }
bool is_ascii_alpha(char32_t c) { return is_ascii_upper_alpha(c) || is_ascii_lower_alpha(c); }
bool is_ascii_digit(char32_t c) { return c >= '0' && c <= '9'; }
bool is_ascii_alphanumeric(char32_t c) { return is_ascii_alpha(c) || is_ascii_digit(c); }
bool is_ascii_upper_hex_digit(char32_t c) { return c >= 'A' && c <= 'F'; }
bool is_ascii_lower_hex_digit(char32_t c) { return c >= 'a' && c <= 'f'; }
bool is_ascii_hex_digit(char32_t c) {
    return is_ascii_digit(c) || is_ascii_upper_hex_digit(c) || is_ascii_lower_hex_digit(c);
}
char32_t to_lower(char32_t c) { return is_ascii_upper_alpha(c) ? c + 0x20 : c; }
// Tab, LF, FF and space: the whitespace the tokeniser's states switch on.
bool is_tag_whitespace(char32_t c) { return c == '\t' || c == '\n' || c == '\f' || c == ' '; }

struct Entity {
    std::string_view name;
    char32_t first;
    char32_t second;  // 0 if it stands for one code point
};

constexpr Entity kEntities[] = {
#include "html/entities.inc"
};
constexpr size_t kLongestEntityName = 32;

// Windows-1252's meanings for numeric references to C1 controls.
char32_t c1_replacement(uint32_t code) {
    switch (code) {
    case 0x80: return 0x20AC;
    case 0x82: return 0x201A;
    case 0x83: return 0x0192;
    case 0x84: return 0x201E;
    case 0x85: return 0x2026;
    case 0x86: return 0x2020;
    case 0x87: return 0x2021;
    case 0x88: return 0x02C6;
    case 0x89: return 0x2030;
    case 0x8A: return 0x0160;
    case 0x8B: return 0x2039;
    case 0x8C: return 0x0152;
    case 0x8E: return 0x017D;
    case 0x91: return 0x2018;
    case 0x92: return 0x2019;
    case 0x93: return 0x201C;
    case 0x94: return 0x201D;
    case 0x95: return 0x2022;
    case 0x96: return 0x2013;
    case 0x97: return 0x2014;
    case 0x98: return 0x02DC;
    case 0x99: return 0x2122;
    case 0x9A: return 0x0161;
    case 0x9B: return 0x203A;
    case 0x9C: return 0x0153;
    case 0x9E: return 0x017E;
    case 0x9F: return 0x0178;
    default: return code;
    }
}

}  // namespace

using S = Tokeniser::State;

Token Tokeniser::next() {
    while (pending_.empty()) {
        if (eof_emitted_) return EndOfFile{};
        step();
    }
    Token token = std::move(pending_.front());
    pending_.pop_front();
    if (std::holds_alternative<EndOfFile>(token)) eof_emitted_ = true;
    return token;
}

char32_t Tokeniser::consume() {
    char32_t c = pos_ < input_.size() ? input_[pos_] : kEof;
    pos_++;
    return c;
}

void Tokeniser::reconsume_in(State state) {
    pos_--;
    state_ = state;
}

bool Tokeniser::next_chars_are(std::u32string_view s, bool case_insensitive) const {
    if (input_.size() - std::min(pos_, input_.size()) < s.size()) return false;
    for (size_t i = 0; i < s.size(); i++) {
        char32_t c = input_[pos_ + i];
        if (case_insensitive ? to_lower(c) != to_lower(s[i]) : c != s[i]) return false;
    }
    return true;
}

Tag& Tokeniser::tag() {
    return std::visit([](auto& t) -> Tag& { return t; }, tag_);
}

void Tokeniser::start_attribute() {
    finish_attribute();
    attribute_ = Attribute{};
}

// A duplicate is dropped, as the spec says to on leaving the attribute
// name state; checking here, as the attribute joins the tag, is the same.
void Tokeniser::finish_attribute() {
    if (!attribute_) return;
    auto& attributes = tag().attributes;
    bool duplicate = std::any_of(attributes.begin(), attributes.end(),
                                 [&](const Attribute& a) { return a.name == attribute_->name; });
    if (!duplicate) attributes.push_back(std::move(*attribute_));
    attribute_.reset();
}

void Tokeniser::emit_tag() {
    finish_attribute();
    if (auto* start = std::get_if<StartTag>(&tag_)) {
        last_start_tag_ = start->name;
        emit(std::move(*start));
    } else {
        emit(std::move(std::get<EndTag>(tag_)));
    }
}

bool Tokeniser::is_appropriate_end_tag() {
    return std::holds_alternative<EndTag>(tag_) && last_start_tag_ &&
           *last_start_tag_ == tag().name;
}

bool Tokeniser::consumed_as_part_of_attribute() const {
    return return_state_ == S::AttributeValueDoubleQuoted ||
           return_state_ == S::AttributeValueSingleQuoted ||
           return_state_ == S::AttributeValueUnquoted;
}

void Tokeniser::flush_character_reference() {
    for (char32_t c : temporary_buffer_) {
        if (consumed_as_part_of_attribute())
            attribute_->value += c;
        else
            emit_char(c);
    }
}

// The RCDATA, RAWTEXT, script data and script data escaped end tag open
// states, which differ only in the states they go to.
void Tokeniser::end_tag_open(char32_t c, State name_state, State text_state) {
    if (is_ascii_alpha(c)) {
        tag_ = EndTag{};
        reconsume_in(name_state);
    } else {
        emit_char('<');
        emit_char('/');
        reconsume_in(text_state);
    }
}

// The four end tag name states likewise.
void Tokeniser::end_tag_name(char32_t c, State text_state) {
    if (is_tag_whitespace(c) && is_appropriate_end_tag()) {
        state_ = S::BeforeAttributeName;
    } else if (c == '/' && is_appropriate_end_tag()) {
        state_ = S::SelfClosingStartTag;
    } else if (c == '>' && is_appropriate_end_tag()) {
        state_ = S::Data;
        emit_tag();
    } else if (is_ascii_alpha(c)) {
        tag().name += to_lower(c);
        temporary_buffer_ += c;
    } else {
        emit_char('<');
        emit_char('/');
        for (char32_t b : temporary_buffer_) emit_char(b);
        reconsume_in(text_state);
    }
}

void Tokeniser::named_character_reference() {
    // The longest name in the table that the input goes on with.
    const Entity* match = nullptr;
    std::string key;
    for (size_t len = 1; len <= kLongestEntityName && pos_ + len <= input_.size(); len++) {
        char32_t c = input_[pos_ + len - 1];
        if (c > 0x7F) break;
        key += static_cast<char>(c);
        auto it = std::lower_bound(std::begin(kEntities), std::end(kEntities), key,
                                   [](const Entity& e, const std::string& k) { return e.name < k; });
        if (it == std::end(kEntities) || !it->name.starts_with(key)) break;
        if (it->name == key) match = it;
    }

    if (!match) {
        flush_character_reference();
        state_ = S::AmbiguousAmpersand;
        return;
    }
    for (size_t i = 0; i < match->name.size(); i++) temporary_buffer_ += consume();
    char32_t next = pos_ < input_.size() ? input_[pos_] : kEof;
    if (consumed_as_part_of_attribute() && !match->name.ends_with(';') &&
        (next == '=' || is_ascii_alphanumeric(next))) {
        // For historical reasons, "&copy=1" in an attribute stays as it is.
        flush_character_reference();
        state_ = return_state_;
        return;
    }
    temporary_buffer_ = match->first;
    if (match->second) temporary_buffer_ += match->second;
    flush_character_reference();
    state_ = return_state_;
}

void Tokeniser::numeric_character_reference_end() {
    uint32_t& code = character_reference_code_;
    if (code == 0 || code > 0x10FFFF || (code >= 0xD800 && code <= 0xDFFF))
        code = 0xFFFD;
    else
        code = c1_replacement(code);
    temporary_buffer_ = static_cast<char32_t>(code);
    flush_character_reference();
    state_ = return_state_;
}

void Tokeniser::step() {
    switch (state_) {
    case S::Data: {
        char32_t c = consume();
        if (c == '&') {
            return_state_ = S::Data;
            state_ = S::CharacterReference;
        } else if (c == '<') {
            state_ = S::TagOpen;
        } else if (c == kEof) {
            emit(EndOfFile{});
        } else {
            emit_char(c);  // including U+0000, which tree construction handles
        }
        break;
    }

    case S::Rcdata: {
        char32_t c = consume();
        if (c == '&') {
            return_state_ = S::Rcdata;
            state_ = S::CharacterReference;
        } else if (c == '<') {
            state_ = S::RcdataLessThanSign;
        } else if (c == 0) {
            emit_char(0xFFFD);
        } else if (c == kEof) {
            emit(EndOfFile{});
        } else {
            emit_char(c);
        }
        break;
    }

    case S::Rawtext:
    case S::ScriptData: {
        char32_t c = consume();
        if (c == '<') {
            state_ = state_ == S::Rawtext ? S::RawtextLessThanSign : S::ScriptDataLessThanSign;
        } else if (c == 0) {
            emit_char(0xFFFD);
        } else if (c == kEof) {
            emit(EndOfFile{});
        } else {
            emit_char(c);
        }
        break;
    }

    case S::Plaintext: {
        char32_t c = consume();
        if (c == 0)
            emit_char(0xFFFD);
        else if (c == kEof)
            emit(EndOfFile{});
        else
            emit_char(c);
        break;
    }

    case S::TagOpen: {
        char32_t c = consume();
        if (c == '!') {
            state_ = S::MarkupDeclarationOpen;
        } else if (c == '/') {
            state_ = S::EndTagOpen;
        } else if (is_ascii_alpha(c)) {
            tag_ = StartTag{};
            reconsume_in(S::TagName);
        } else if (c == '?') {
            temporary_buffer_.clear();
            state_ = S::ProcessingInstructionOpen;
        } else if (c == kEof) {
            emit_char('<');
            emit(EndOfFile{});
        } else {
            emit_char('<');
            reconsume_in(S::Data);
        }
        break;
    }

    case S::EndTagOpen: {
        char32_t c = consume();
        if (is_ascii_alpha(c)) {
            tag_ = EndTag{};
            reconsume_in(S::TagName);
        } else if (c == '>') {
            state_ = S::Data;
        } else if (c == kEof) {
            emit_char('<');
            emit_char('/');
            emit(EndOfFile{});
        } else {
            comment_ = {};
            reconsume_in(S::BogusComment);
        }
        break;
    }

    case S::TagName: {
        char32_t c = consume();
        if (is_tag_whitespace(c)) {
            state_ = S::BeforeAttributeName;
        } else if (c == '/') {
            state_ = S::SelfClosingStartTag;
        } else if (c == '>') {
            state_ = S::Data;
            emit_tag();
        } else if (c == 0) {
            tag().name += 0xFFFD;
        } else if (c == kEof) {
            emit(EndOfFile{});
        } else {
            tag().name += to_lower(c);
        }
        break;
    }

    case S::RcdataLessThanSign:
    case S::RawtextLessThanSign: {
        char32_t c = consume();
        bool rcdata = state_ == S::RcdataLessThanSign;
        if (c == '/') {
            temporary_buffer_.clear();
            state_ = rcdata ? S::RcdataEndTagOpen : S::RawtextEndTagOpen;
        } else {
            emit_char('<');
            reconsume_in(rcdata ? S::Rcdata : S::Rawtext);
        }
        break;
    }

    case S::RcdataEndTagOpen:
        end_tag_open(consume(), S::RcdataEndTagName, S::Rcdata);
        break;
    case S::RcdataEndTagName:
        end_tag_name(consume(), S::Rcdata);
        break;
    case S::RawtextEndTagOpen:
        end_tag_open(consume(), S::RawtextEndTagName, S::Rawtext);
        break;
    case S::RawtextEndTagName:
        end_tag_name(consume(), S::Rawtext);
        break;

    case S::ScriptDataLessThanSign: {
        char32_t c = consume();
        if (c == '/') {
            temporary_buffer_.clear();
            state_ = S::ScriptDataEndTagOpen;
        } else if (c == '!') {
            state_ = S::ScriptDataEscapeStart;
            emit_char('<');
            emit_char('!');
        } else {
            emit_char('<');
            reconsume_in(S::ScriptData);
        }
        break;
    }

    case S::ScriptDataEndTagOpen:
        end_tag_open(consume(), S::ScriptDataEndTagName, S::ScriptData);
        break;
    case S::ScriptDataEndTagName:
        end_tag_name(consume(), S::ScriptData);
        break;

    case S::ScriptDataEscapeStart:
    case S::ScriptDataEscapeStartDash: {
        char32_t c = consume();
        if (c == '-') {
            state_ = state_ == S::ScriptDataEscapeStart ? S::ScriptDataEscapeStartDash
                                                        : S::ScriptDataEscapedDashDash;
            emit_char('-');
        } else {
            reconsume_in(S::ScriptData);
        }
        break;
    }

    case S::ScriptDataEscaped: {
        char32_t c = consume();
        if (c == '-') {
            state_ = S::ScriptDataEscapedDash;
            emit_char('-');
        } else if (c == '<') {
            state_ = S::ScriptDataEscapedLessThanSign;
        } else if (c == 0) {
            emit_char(0xFFFD);
        } else if (c == kEof) {
            emit(EndOfFile{});
        } else {
            emit_char(c);
        }
        break;
    }

    case S::ScriptDataEscapedDash: {
        char32_t c = consume();
        if (c == '-') {
            state_ = S::ScriptDataEscapedDashDash;
            emit_char('-');
        } else if (c == '<') {
            state_ = S::ScriptDataEscapedLessThanSign;
        } else if (c == 0) {
            state_ = S::ScriptDataEscaped;
            emit_char(0xFFFD);
        } else if (c == kEof) {
            emit(EndOfFile{});
        } else {
            state_ = S::ScriptDataEscaped;
            emit_char(c);
        }
        break;
    }

    case S::ScriptDataEscapedDashDash: {
        char32_t c = consume();
        if (c == '-') {
            emit_char('-');
        } else if (c == '<') {
            state_ = S::ScriptDataEscapedLessThanSign;
        } else if (c == '>') {
            state_ = S::ScriptData;
            emit_char('>');
        } else if (c == 0) {
            state_ = S::ScriptDataEscaped;
            emit_char(0xFFFD);
        } else if (c == kEof) {
            emit(EndOfFile{});
        } else {
            state_ = S::ScriptDataEscaped;
            emit_char(c);
        }
        break;
    }

    case S::ScriptDataEscapedLessThanSign: {
        char32_t c = consume();
        if (c == '/') {
            temporary_buffer_.clear();
            state_ = S::ScriptDataEscapedEndTagOpen;
        } else if (is_ascii_alpha(c)) {
            temporary_buffer_.clear();
            emit_char('<');
            reconsume_in(S::ScriptDataDoubleEscapeStart);
        } else {
            emit_char('<');
            reconsume_in(S::ScriptDataEscaped);
        }
        break;
    }

    case S::ScriptDataEscapedEndTagOpen:
        end_tag_open(consume(), S::ScriptDataEscapedEndTagName, S::ScriptDataEscaped);
        break;
    case S::ScriptDataEscapedEndTagName:
        end_tag_name(consume(), S::ScriptDataEscaped);
        break;

    // The double escape start and end states differ only in which way
    // "script" in the temporary buffer sends them.
    case S::ScriptDataDoubleEscapeStart:
    case S::ScriptDataDoubleEscapeEnd: {
        bool start = state_ == S::ScriptDataDoubleEscapeStart;
        char32_t c = consume();
        if (is_tag_whitespace(c) || c == '/' || c == '>') {
            bool is_script = temporary_buffer_ == U"script";
            state_ = is_script == start ? S::ScriptDataDoubleEscaped : S::ScriptDataEscaped;
            emit_char(c);
        } else if (is_ascii_alpha(c)) {
            temporary_buffer_ += to_lower(c);
            emit_char(c);
        } else {
            reconsume_in(start ? S::ScriptDataEscaped : S::ScriptDataDoubleEscaped);
        }
        break;
    }

    case S::ScriptDataDoubleEscaped: {
        char32_t c = consume();
        if (c == '-') {
            state_ = S::ScriptDataDoubleEscapedDash;
            emit_char('-');
        } else if (c == '<') {
            state_ = S::ScriptDataDoubleEscapedLessThanSign;
            emit_char('<');
        } else if (c == 0) {
            emit_char(0xFFFD);
        } else if (c == kEof) {
            emit(EndOfFile{});
        } else {
            emit_char(c);
        }
        break;
    }

    case S::ScriptDataDoubleEscapedDash: {
        char32_t c = consume();
        if (c == '-') {
            state_ = S::ScriptDataDoubleEscapedDashDash;
            emit_char('-');
        } else if (c == '<') {
            state_ = S::ScriptDataDoubleEscapedLessThanSign;
            emit_char('<');
        } else if (c == 0) {
            state_ = S::ScriptDataDoubleEscaped;
            emit_char(0xFFFD);
        } else if (c == kEof) {
            emit(EndOfFile{});
        } else {
            state_ = S::ScriptDataDoubleEscaped;
            emit_char(c);
        }
        break;
    }

    case S::ScriptDataDoubleEscapedDashDash: {
        char32_t c = consume();
        if (c == '-') {
            emit_char('-');
        } else if (c == '<') {
            state_ = S::ScriptDataDoubleEscapedLessThanSign;
            emit_char('<');
        } else if (c == '>') {
            state_ = S::ScriptData;
            emit_char('>');
        } else if (c == 0) {
            state_ = S::ScriptDataDoubleEscaped;
            emit_char(0xFFFD);
        } else if (c == kEof) {
            emit(EndOfFile{});
        } else {
            state_ = S::ScriptDataDoubleEscaped;
            emit_char(c);
        }
        break;
    }

    case S::ScriptDataDoubleEscapedLessThanSign: {
        char32_t c = consume();
        if (c == '/') {
            temporary_buffer_.clear();
            state_ = S::ScriptDataDoubleEscapeEnd;
            emit_char('/');
        } else {
            reconsume_in(S::ScriptDataDoubleEscaped);
        }
        break;
    }

    case S::BeforeAttributeName: {
        char32_t c = consume();
        if (is_tag_whitespace(c)) {
            // ignored
        } else if (c == '/' || c == '>' || c == kEof) {
            reconsume_in(S::AfterAttributeName);
        } else if (c == '=') {
            start_attribute();
            attribute_->name = U"=";
            state_ = S::AttributeName;
        } else {
            start_attribute();
            reconsume_in(S::AttributeName);
        }
        break;
    }

    case S::AttributeName: {
        char32_t c = consume();
        if (is_tag_whitespace(c) || c == '/' || c == '>' || c == kEof) {
            reconsume_in(S::AfterAttributeName);
        } else if (c == '=') {
            state_ = S::BeforeAttributeValue;
        } else if (c == 0) {
            attribute_->name += 0xFFFD;
        } else {
            attribute_->name += to_lower(c);  // including " ' <, a parse error
        }
        break;
    }

    case S::AfterAttributeName: {
        char32_t c = consume();
        if (is_tag_whitespace(c)) {
            // ignored
        } else if (c == '/') {
            state_ = S::SelfClosingStartTag;
        } else if (c == '=') {
            state_ = S::BeforeAttributeValue;
        } else if (c == '>') {
            state_ = S::Data;
            emit_tag();
        } else if (c == kEof) {
            emit(EndOfFile{});
        } else {
            start_attribute();
            reconsume_in(S::AttributeName);
        }
        break;
    }

    case S::BeforeAttributeValue: {
        char32_t c = consume();
        if (is_tag_whitespace(c)) {
            // ignored
        } else if (c == '"') {
            state_ = S::AttributeValueDoubleQuoted;
        } else if (c == '\'') {
            state_ = S::AttributeValueSingleQuoted;
        } else if (c == '>') {
            state_ = S::Data;
            emit_tag();
        } else {
            reconsume_in(S::AttributeValueUnquoted);
        }
        break;
    }

    case S::AttributeValueDoubleQuoted:
    case S::AttributeValueSingleQuoted: {
        char32_t quote = state_ == S::AttributeValueDoubleQuoted ? '"' : '\'';
        char32_t c = consume();
        if (c == quote) {
            state_ = S::AfterAttributeValueQuoted;
        } else if (c == '&') {
            return_state_ = state_;
            state_ = S::CharacterReference;
        } else if (c == 0) {
            attribute_->value += 0xFFFD;
        } else if (c == kEof) {
            emit(EndOfFile{});
        } else {
            attribute_->value += c;
        }
        break;
    }

    case S::AttributeValueUnquoted: {
        char32_t c = consume();
        if (is_tag_whitespace(c)) {
            state_ = S::BeforeAttributeName;
        } else if (c == '&') {
            return_state_ = S::AttributeValueUnquoted;
            state_ = S::CharacterReference;
        } else if (c == '>') {
            state_ = S::Data;
            emit_tag();
        } else if (c == 0) {
            attribute_->value += 0xFFFD;
        } else if (c == kEof) {
            emit(EndOfFile{});
        } else {
            attribute_->value += c;  // including " ' < = `, a parse error
        }
        break;
    }

    case S::AfterAttributeValueQuoted: {
        char32_t c = consume();
        if (is_tag_whitespace(c)) {
            state_ = S::BeforeAttributeName;
        } else if (c == '/') {
            state_ = S::SelfClosingStartTag;
        } else if (c == '>') {
            state_ = S::Data;
            emit_tag();
        } else if (c == kEof) {
            emit(EndOfFile{});
        } else {
            reconsume_in(S::BeforeAttributeName);
        }
        break;
    }

    case S::SelfClosingStartTag: {
        char32_t c = consume();
        if (c == '>') {
            tag().self_closing = true;
            state_ = S::Data;
            emit_tag();
        } else if (c == kEof) {
            emit(EndOfFile{});
        } else {
            reconsume_in(S::BeforeAttributeName);
        }
        break;
    }

    case S::BogusComment: {
        char32_t c = consume();
        if (c == '>') {
            state_ = S::Data;
            emit(comment_);
        } else if (c == kEof) {
            emit(comment_);
            emit(EndOfFile{});
        } else if (c == 0) {
            comment_.data += 0xFFFD;
        } else {
            comment_.data += c;
        }
        break;
    }

    case S::MarkupDeclarationOpen:
        if (next_chars_are(U"--", false)) {
            pos_ += 2;
            comment_ = {};
            state_ = S::CommentStart;
        } else if (next_chars_are(U"DOCTYPE", true)) {
            pos_ += 7;
            state_ = S::Doctype;
        } else if (next_chars_are(U"[CDATA[", false)) {
            pos_ += 7;
            if (in_foreign_content_) {
                state_ = S::CdataSection;
            } else {
                comment_ = {U"[CDATA["};
                state_ = S::BogusComment;
            }
        } else {
            comment_ = {};
            state_ = S::BogusComment;
        }
        break;

    case S::CommentStart: {
        char32_t c = consume();
        if (c == '-') {
            state_ = S::CommentStartDash;
        } else if (c == '>') {
            state_ = S::Data;
            emit(comment_);
        } else {
            reconsume_in(S::Comment);
        }
        break;
    }

    case S::CommentStartDash: {
        char32_t c = consume();
        if (c == '-') {
            state_ = S::CommentEnd;
        } else if (c == '>') {
            state_ = S::Data;
            emit(comment_);
        } else if (c == kEof) {
            emit(comment_);
            emit(EndOfFile{});
        } else {
            comment_.data += '-';
            reconsume_in(S::Comment);
        }
        break;
    }

    case S::Comment: {
        char32_t c = consume();
        if (c == '<') {
            comment_.data += c;
            state_ = S::CommentLessThanSign;
        } else if (c == '-') {
            state_ = S::CommentEndDash;
        } else if (c == 0) {
            comment_.data += 0xFFFD;
        } else if (c == kEof) {
            emit(comment_);
            emit(EndOfFile{});
        } else {
            comment_.data += c;
        }
        break;
    }

    case S::CommentLessThanSign: {
        char32_t c = consume();
        if (c == '!') {
            comment_.data += c;
            state_ = S::CommentLessThanSignBang;
        } else if (c == '<') {
            comment_.data += c;
        } else {
            reconsume_in(S::Comment);
        }
        break;
    }

    case S::CommentLessThanSignBang:
        if (consume() == '-')
            state_ = S::CommentLessThanSignBangDash;
        else
            reconsume_in(S::Comment);
        break;

    case S::CommentLessThanSignBangDash:
        if (consume() == '-')
            state_ = S::CommentLessThanSignBangDashDash;
        else
            reconsume_in(S::CommentEndDash);
        break;

    case S::CommentLessThanSignBangDashDash:
        consume();  // anything but > or EOF is a nested-comment parse error
        reconsume_in(S::CommentEnd);
        break;

    case S::CommentEndDash: {
        char32_t c = consume();
        if (c == '-') {
            state_ = S::CommentEnd;
        } else if (c == kEof) {
            emit(comment_);
            emit(EndOfFile{});
        } else {
            comment_.data += '-';
            reconsume_in(S::Comment);
        }
        break;
    }

    case S::CommentEnd: {
        char32_t c = consume();
        if (c == '>') {
            state_ = S::Data;
            emit(comment_);
        } else if (c == '!') {
            state_ = S::CommentEndBang;
        } else if (c == '-') {
            comment_.data += '-';
        } else if (c == kEof) {
            emit(comment_);
            emit(EndOfFile{});
        } else {
            comment_.data += U"--";
            reconsume_in(S::Comment);
        }
        break;
    }

    case S::CommentEndBang: {
        char32_t c = consume();
        if (c == '-') {
            comment_.data += U"--!";
            state_ = S::CommentEndDash;
        } else if (c == '>') {
            state_ = S::Data;
            emit(comment_);
        } else if (c == kEof) {
            emit(comment_);
            emit(EndOfFile{});
        } else {
            comment_.data += U"--!";
            reconsume_in(S::Comment);
        }
        break;
    }

    case S::Doctype: {
        char32_t c = consume();
        if (is_tag_whitespace(c)) {
            state_ = S::BeforeDoctypeName;
        } else if (c == '>') {
            reconsume_in(S::BeforeDoctypeName);
        } else if (c == kEof) {
            doctype_ = {};
            doctype_.force_quirks = true;
            emit(doctype_);
            emit(EndOfFile{});
        } else {
            reconsume_in(S::BeforeDoctypeName);
        }
        break;
    }

    case S::BeforeDoctypeName: {
        char32_t c = consume();
        if (is_tag_whitespace(c)) {
            // ignored
        } else if (c == '>') {
            doctype_ = {};
            doctype_.force_quirks = true;
            state_ = S::Data;
            emit(doctype_);
        } else if (c == kEof) {
            doctype_ = {};
            doctype_.force_quirks = true;
            emit(doctype_);
            emit(EndOfFile{});
        } else {
            doctype_ = {};
            doctype_.name = std::u32string(1, c == 0 ? 0xFFFD : to_lower(c));
            state_ = S::DoctypeName;
        }
        break;
    }

    case S::DoctypeName: {
        char32_t c = consume();
        if (is_tag_whitespace(c)) {
            state_ = S::AfterDoctypeName;
        } else if (c == '>') {
            state_ = S::Data;
            emit(doctype_);
        } else if (c == 0) {
            *doctype_.name += 0xFFFD;
        } else if (c == kEof) {
            doctype_.force_quirks = true;
            emit(doctype_);
            emit(EndOfFile{});
        } else {
            *doctype_.name += to_lower(c);
        }
        break;
    }

    case S::AfterDoctypeName: {
        char32_t c = consume();
        if (is_tag_whitespace(c)) {
            // ignored
        } else if (c == '>') {
            state_ = S::Data;
            emit(doctype_);
        } else if (c == kEof) {
            doctype_.force_quirks = true;
            emit(doctype_);
            emit(EndOfFile{});
        } else {
            pos_--;  // the six characters start with this one
            if (next_chars_are(U"PUBLIC", true)) {
                pos_ += 6;
                state_ = S::AfterDoctypePublicKeyword;
            } else if (next_chars_are(U"SYSTEM", true)) {
                pos_ += 6;
                state_ = S::AfterDoctypeSystemKeyword;
            } else {
                doctype_.force_quirks = true;
                state_ = S::BogusDoctype;
            }
        }
        break;
    }

    // After a PUBLIC or SYSTEM keyword, and before either identifier: the
    // keyword states let a quote follow without whitespace (a parse
    // error), the before states skip whitespace.
    case S::AfterDoctypePublicKeyword:
    case S::BeforeDoctypePublicIdentifier:
    case S::AfterDoctypeSystemKeyword:
    case S::BeforeDoctypeSystemIdentifier: {
        bool is_public = state_ == S::AfterDoctypePublicKeyword ||
                         state_ == S::BeforeDoctypePublicIdentifier;
        bool is_keyword_state = state_ == S::AfterDoctypePublicKeyword ||
                                state_ == S::AfterDoctypeSystemKeyword;
        auto& id = is_public ? doctype_.public_id : doctype_.system_id;
        char32_t c = consume();
        if (is_tag_whitespace(c)) {
            if (is_keyword_state)
                state_ = is_public ? S::BeforeDoctypePublicIdentifier
                                   : S::BeforeDoctypeSystemIdentifier;
        } else if (c == '"') {
            id = U"";
            state_ = is_public ? S::DoctypePublicIdentifierDoubleQuoted
                               : S::DoctypeSystemIdentifierDoubleQuoted;
        } else if (c == '\'') {
            id = U"";
            state_ = is_public ? S::DoctypePublicIdentifierSingleQuoted
                               : S::DoctypeSystemIdentifierSingleQuoted;
        } else if (c == '>') {
            doctype_.force_quirks = true;
            state_ = S::Data;
            emit(doctype_);
        } else if (c == kEof) {
            doctype_.force_quirks = true;
            emit(doctype_);
            emit(EndOfFile{});
        } else {
            doctype_.force_quirks = true;
            reconsume_in(S::BogusDoctype);
        }
        break;
    }

    case S::DoctypePublicIdentifierDoubleQuoted:
    case S::DoctypePublicIdentifierSingleQuoted:
    case S::DoctypeSystemIdentifierDoubleQuoted:
    case S::DoctypeSystemIdentifierSingleQuoted: {
        bool is_public = state_ == S::DoctypePublicIdentifierDoubleQuoted ||
                         state_ == S::DoctypePublicIdentifierSingleQuoted;
        char32_t quote = state_ == S::DoctypePublicIdentifierDoubleQuoted ||
                                 state_ == S::DoctypeSystemIdentifierDoubleQuoted
                             ? '"'
                             : '\'';
        auto& id = is_public ? doctype_.public_id : doctype_.system_id;
        char32_t c = consume();
        if (c == quote) {
            state_ = is_public ? S::AfterDoctypePublicIdentifier : S::AfterDoctypeSystemIdentifier;
        } else if (c == 0) {
            *id += 0xFFFD;
        } else if (c == '>') {
            doctype_.force_quirks = true;
            state_ = S::Data;
            emit(doctype_);
        } else if (c == kEof) {
            doctype_.force_quirks = true;
            emit(doctype_);
            emit(EndOfFile{});
        } else {
            *id += c;
        }
        break;
    }

    // These two differ only in that the first needs no whitespace before
    // a quote (a parse error) and the second skips it.
    case S::AfterDoctypePublicIdentifier:
    case S::BetweenDoctypePublicAndSystemIdentifiers: {
        char32_t c = consume();
        if (is_tag_whitespace(c)) {
            state_ = S::BetweenDoctypePublicAndSystemIdentifiers;
        } else if (c == '>') {
            state_ = S::Data;
            emit(doctype_);
        } else if (c == '"') {
            doctype_.system_id = U"";
            state_ = S::DoctypeSystemIdentifierDoubleQuoted;
        } else if (c == '\'') {
            doctype_.system_id = U"";
            state_ = S::DoctypeSystemIdentifierSingleQuoted;
        } else if (c == kEof) {
            doctype_.force_quirks = true;
            emit(doctype_);
            emit(EndOfFile{});
        } else {
            doctype_.force_quirks = true;
            reconsume_in(S::BogusDoctype);
        }
        break;
    }

    case S::AfterDoctypeSystemIdentifier: {
        char32_t c = consume();
        if (is_tag_whitespace(c)) {
            // ignored
        } else if (c == '>') {
            state_ = S::Data;
            emit(doctype_);
        } else if (c == kEof) {
            doctype_.force_quirks = true;
            emit(doctype_);
            emit(EndOfFile{});
        } else {
            reconsume_in(S::BogusDoctype);  // without setting force-quirks
        }
        break;
    }

    case S::BogusDoctype: {
        char32_t c = consume();
        if (c == '>') {
            state_ = S::Data;
            emit(doctype_);
        } else if (c == kEof) {
            emit(doctype_);
            emit(EndOfFile{});
        }
        break;
    }

    case S::CdataSection: {
        char32_t c = consume();
        if (c == ']')
            state_ = S::CdataSectionBracket;
        else if (c == kEof)
            emit(EndOfFile{});
        else
            emit_char(c);
        break;
    }

    case S::CdataSectionBracket:
        if (consume() == ']') {
            state_ = S::CdataSectionEnd;
        } else {
            emit_char(']');
            reconsume_in(S::CdataSection);
        }
        break;

    case S::CdataSectionEnd: {
        char32_t c = consume();
        if (c == ']') {
            emit_char(']');
        } else if (c == '>') {
            state_ = S::Data;
        } else {
            emit_char(']');
            emit_char(']');
            reconsume_in(S::CdataSection);
        }
        break;
    }

    case S::ProcessingInstructionOpen: {
        char32_t c = consume();
        if (is_ascii_alpha(c) || c == '_') {
            reconsume_in(S::ProcessingInstructionTarget);
        } else if (c == kEof) {
            emit(EndOfFile{});
        } else {
            comment_ = {U"?" + temporary_buffer_};
            reconsume_in(S::BogusComment);
        }
        break;
    }

    case S::ProcessingInstructionTarget: {
        char32_t c = consume();
        if (is_tag_whitespace(c) || c == '?' || c == '>') {
            std::u32string lowered;
            for (char32_t t : temporary_buffer_) lowered += to_lower(t);
            if (lowered == U"xml" || lowered == U"xml-stylesheet") {
                comment_ = {U"?" + temporary_buffer_};
                reconsume_in(S::BogusComment);
            } else {
                processing_instruction_ = {temporary_buffer_, U""};
                reconsume_in(S::AfterProcessingInstructionTarget);
            }
        } else if (is_ascii_alphanumeric(c) || c == '-' || c == '_') {
            temporary_buffer_ += c;
        } else if (c == kEof) {
            emit(EndOfFile{});
        } else {
            comment_ = {U"?" + temporary_buffer_};
            reconsume_in(S::BogusComment);
        }
        break;
    }

    case S::AfterProcessingInstructionTarget:
        if (!is_tag_whitespace(consume())) reconsume_in(S::ProcessingInstructionData);
        break;

    case S::ProcessingInstructionData: {
        char32_t c = consume();
        if (c == '?') {
            state_ = S::ProcessingInstructionQuestionable;
        } else if (c == '>') {
            state_ = S::Data;
            emit(processing_instruction_);
        } else if (c == kEof) {
            emit(EndOfFile{});
        } else {
            processing_instruction_.data += c;
        }
        break;
    }

    case S::ProcessingInstructionQuestionable: {
        char32_t c = consume();
        if (c == '>') {
            state_ = S::Data;
            emit(processing_instruction_);
        } else if (c == kEof) {
            emit(EndOfFile{});
        } else {
            processing_instruction_.data += '?';
            reconsume_in(S::ProcessingInstructionData);
        }
        break;
    }

    case S::CharacterReference: {
        temporary_buffer_ = U"&";
        char32_t c = consume();
        if (is_ascii_alphanumeric(c)) {
            reconsume_in(S::NamedCharacterReference);
        } else if (c == '#') {
            temporary_buffer_ += c;
            state_ = S::NumericCharacterReference;
        } else {
            flush_character_reference();
            reconsume_in(return_state_);
        }
        break;
    }

    case S::NamedCharacterReference:
        named_character_reference();
        break;

    case S::AmbiguousAmpersand: {
        char32_t c = consume();
        if (is_ascii_alphanumeric(c)) {
            if (consumed_as_part_of_attribute())
                attribute_->value += c;
            else
                emit_char(c);
        } else {
            reconsume_in(return_state_);  // ";" here is a parse error
        }
        break;
    }

    case S::NumericCharacterReference: {
        character_reference_code_ = 0;
        char32_t c = consume();
        if (c == 'x' || c == 'X') {
            temporary_buffer_ += c;
            state_ = S::HexadecimalCharacterReferenceStart;
        } else if (is_ascii_digit(c)) {
            reconsume_in(S::DecimalCharacterReference);
        } else {
            flush_character_reference();
            reconsume_in(return_state_);
        }
        break;
    }

    case S::HexadecimalCharacterReferenceStart:
        if (is_ascii_hex_digit(consume())) {
            reconsume_in(S::HexadecimalCharacterReference);
        } else {
            flush_character_reference();
            reconsume_in(return_state_);
        }
        break;

    case S::HexadecimalCharacterReference:
    case S::DecimalCharacterReference: {
        bool hex = state_ == S::HexadecimalCharacterReference;
        char32_t c = consume();
        int digit = -1;
        if (is_ascii_digit(c))
            digit = c - '0';
        else if (hex && is_ascii_upper_hex_digit(c))
            digit = c - 'A' + 10;
        else if (hex && is_ascii_lower_hex_digit(c))
            digit = c - 'a' + 10;

        if (digit >= 0) {
            // Past U+10FFFF it's U+FFFD whatever follows; stopping there
            // keeps it from overflowing.
            if (character_reference_code_ <= 0x10FFFF)
                character_reference_code_ = character_reference_code_ * (hex ? 16 : 10) + digit;
        } else if (c == ';') {
            state_ = S::NumericCharacterReferenceEnd;
        } else {
            reconsume_in(S::NumericCharacterReferenceEnd);
        }
        break;
    }

    case S::NumericCharacterReferenceEnd:
        numeric_character_reference_end();
        break;
    }
}

}  // namespace html
