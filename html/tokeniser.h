#pragma once

#include <deque>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace html {

struct Attribute {
    std::u32string name;
    std::u32string value;
};

// The name and identifiers are nullopt when missing, which the spec
// tells apart from empty.
struct Doctype {
    std::optional<std::u32string> name;
    std::optional<std::u32string> public_id;
    std::optional<std::u32string> system_id;
    bool force_quirks = false;
};

struct Tag {
    std::u32string name;
    bool self_closing = false;
    std::vector<Attribute> attributes;
};
struct StartTag : Tag {};
struct EndTag : Tag {};

struct Comment {
    std::u32string data;
};

struct Character {
    char32_t c;
};

struct ProcessingInstruction {
    std::u32string target;
    std::u32string data;
};

struct EndOfFile {};

using Token =
    std::variant<Doctype, StartTag, EndTag, Comment, Character, ProcessingInstruction, EndOfFile>;

// The HTML spec's tokeniser (section 13.2.5), over a whole page's
// preprocessed text.
class Tokeniser {
public:
    // The spec's states, in its order and with its names.
    enum class State {
        Data,
        Rcdata,
        Rawtext,
        ScriptData,
        Plaintext,
        TagOpen,
        EndTagOpen,
        TagName,
        RcdataLessThanSign,
        RcdataEndTagOpen,
        RcdataEndTagName,
        RawtextLessThanSign,
        RawtextEndTagOpen,
        RawtextEndTagName,
        ScriptDataLessThanSign,
        ScriptDataEndTagOpen,
        ScriptDataEndTagName,
        ScriptDataEscapeStart,
        ScriptDataEscapeStartDash,
        ScriptDataEscaped,
        ScriptDataEscapedDash,
        ScriptDataEscapedDashDash,
        ScriptDataEscapedLessThanSign,
        ScriptDataEscapedEndTagOpen,
        ScriptDataEscapedEndTagName,
        ScriptDataDoubleEscapeStart,
        ScriptDataDoubleEscaped,
        ScriptDataDoubleEscapedDash,
        ScriptDataDoubleEscapedDashDash,
        ScriptDataDoubleEscapedLessThanSign,
        ScriptDataDoubleEscapeEnd,
        BeforeAttributeName,
        AttributeName,
        AfterAttributeName,
        BeforeAttributeValue,
        AttributeValueDoubleQuoted,
        AttributeValueSingleQuoted,
        AttributeValueUnquoted,
        AfterAttributeValueQuoted,
        SelfClosingStartTag,
        BogusComment,
        MarkupDeclarationOpen,
        CommentStart,
        CommentStartDash,
        Comment,
        CommentLessThanSign,
        CommentLessThanSignBang,
        CommentLessThanSignBangDash,
        CommentLessThanSignBangDashDash,
        CommentEndDash,
        CommentEnd,
        CommentEndBang,
        Doctype,
        BeforeDoctypeName,
        DoctypeName,
        AfterDoctypeName,
        AfterDoctypePublicKeyword,
        BeforeDoctypePublicIdentifier,
        DoctypePublicIdentifierDoubleQuoted,
        DoctypePublicIdentifierSingleQuoted,
        AfterDoctypePublicIdentifier,
        BetweenDoctypePublicAndSystemIdentifiers,
        AfterDoctypeSystemKeyword,
        BeforeDoctypeSystemIdentifier,
        DoctypeSystemIdentifierDoubleQuoted,
        DoctypeSystemIdentifierSingleQuoted,
        AfterDoctypeSystemIdentifier,
        BogusDoctype,
        CdataSection,
        CdataSectionBracket,
        CdataSectionEnd,
        ProcessingInstructionOpen,
        ProcessingInstructionTarget,
        AfterProcessingInstructionTarget,
        ProcessingInstructionData,
        ProcessingInstructionQuestionable,
        CharacterReference,
        NamedCharacterReference,
        AmbiguousAmpersand,
        NumericCharacterReference,
        HexadecimalCharacterReferenceStart,
        HexadecimalCharacterReference,
        DecimalCharacterReference,
        NumericCharacterReferenceEnd,
    };

    explicit Tokeniser(std::u32string input) : input_(std::move(input)) {}

    // The next token; EndOfFile for ever once the input has run out.
    Token next();

    // Tree construction switches the state after some start tags.
    void set_state(State state) { state_ = state; }

    // Whether tree construction's adjusted current node is SVG or
    // MathML, where <![CDATA[ starts a CDATA section.
    void set_in_foreign_content(bool foreign) { in_foreign_content_ = foreign; }

private:
    void step();

    char32_t consume();
    void reconsume_in(State state);
    // Whether the input from the next character on starts with s; ASCII
    // case-insensitive if asked.
    bool next_chars_are(std::u32string_view s, bool case_insensitive) const;

    void emit(Token token) { pending_.push_back(std::move(token)); }
    void emit_char(char32_t c) { emit(Character{c}); }
    void emit_tag();

    Tag& tag();
    void start_attribute();
    void finish_attribute();
    bool is_appropriate_end_tag();

    bool consumed_as_part_of_attribute() const;
    void flush_character_reference();

    void end_tag_open(char32_t c, State name_state, State text_state);
    void end_tag_name(char32_t c, State text_state);
    void named_character_reference();
    void numeric_character_reference_end();

    std::u32string input_;
    size_t pos_ = 0;
    State state_ = State::Data;
    State return_state_ = State::Data;
    std::deque<Token> pending_;
    bool eof_emitted_ = false;
    bool in_foreign_content_ = false;

    std::variant<StartTag, EndTag> tag_;
    std::optional<Attribute> attribute_;
    std::optional<std::u32string> last_start_tag_;
    html::Comment comment_;
    html::Doctype doctype_;
    ProcessingInstruction processing_instruction_;
    std::u32string temporary_buffer_;
    uint32_t character_reference_code_ = 0;
};

}  // namespace html
