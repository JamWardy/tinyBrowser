// tinybrowser URL: fetches the page and, until stage 2, prints its text.

#include <cstdio>
#include <iostream>

#include "html/input.h"
#include "html/tokeniser.h"
#include "net/http.h"
#include "net/url.h"
#include "util/utf8.h"

namespace {

using html::Tokeniser;

bool is_ascii_whitespace(char32_t c) {
    return c == '\t' || c == '\n' || c == '\f' || c == '\r' || c == ' ';
}

// Stands in for tree construction until stage 2: switches the tokeniser's
// state after the start tags the spec says to, and keeps the text that
// isn't in script, style or title.
std::u32string page_text(std::u32string input) {
    Tokeniser tokeniser(std::move(input));
    std::u32string text;
    // The element whose text is skipped, while inside one.
    std::optional<std::u32string> skipping;

    for (;;) {
        html::Token token = tokeniser.next();
        if (std::holds_alternative<html::EndOfFile>(token)) break;

        if (auto* start = std::get_if<html::StartTag>(&token)) {
            const std::u32string& name = start->name;
            if (name == U"title" || name == U"textarea") {
                tokeniser.set_state(Tokeniser::State::Rcdata);
            } else if (name == U"style" || name == U"xmp" || name == U"iframe" ||
                       name == U"noembed" || name == U"noframes") {
                tokeniser.set_state(Tokeniser::State::Rawtext);
            } else if (name == U"script") {
                tokeniser.set_state(Tokeniser::State::ScriptData);
            } else if (name == U"plaintext") {
                tokeniser.set_state(Tokeniser::State::Plaintext);
            }
            if (name == U"script" || name == U"style" || name == U"title") skipping = name;
        } else if (auto* end = std::get_if<html::EndTag>(&token)) {
            if (skipping == end->name) skipping.reset();
        } else if (auto* character = std::get_if<html::Character>(&token)) {
            if (!skipping) text += character->c;
        }
    }

    // Each run of whitespace becomes a newline if it holds one, else a space.
    std::u32string out;
    for (size_t i = 0; i < text.size();) {
        if (!is_ascii_whitespace(text[i])) {
            out += text[i++];
            continue;
        }
        bool newline = false;
        while (i < text.size() && is_ascii_whitespace(text[i])) newline |= text[i++] == '\n';
        if (!out.empty()) out += newline ? '\n' : ' ';
    }
    while (!out.empty() && is_ascii_whitespace(out.back())) out.pop_back();
    return out;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 2) {
        std::fprintf(stderr, "usage: tinybrowser URL\n");
        return 2;
    }

    auto url = net::parse_url(util::utf8_decode(argv[1]));
    if (!url) {
        std::fprintf(stderr, "tinybrowser: not a URL: %s\n", argv[1]);
        return 1;
    }

    try {
        net::Response response = net::fetch(*url);
        std::u32string input = html::input_stream(response.header("Content-Type"), response.body);
        std::cout << util::utf8_encode(page_text(std::move(input))) << "\n";
    } catch (const net::NetworkError& e) {
        std::fprintf(stderr, "tinybrowser: %s\n", e.what());
        return 1;
    } catch (const html::UnsupportedPage& e) {
        std::fprintf(stderr, "tinybrowser: %s\n", e.what());
        return 1;
    }
    return 0;
}
