// tinybrowser URL: opens a window on the page.

#include <algorithm>
#include <cstdio>

#include "css/cascade.h"
#include "html/input.h"
#include "html/tree_builder.h"
#include "layout/layout.h"
#include "net/http.h"
#include "net/url.h"
#include "paint/paint.h"
#include "platform/platform.h"
#include "util/utf8.h"

namespace {

// One window's page and its history.
class Browser : public platform::Page {
public:
    void navigate(const net::Url& url) {
        // Following a link after going back drops the pages ahead.
        if (!history_.empty()) history_.resize(index_ + 1);
        history_.push_back(url);
        index_ = history_.size() - 1;
        load(url);
    }

    void back() override {
        if (index_ == 0) return;
        index_--;
        load(history_[index_]);
    }

    // Styles are computed again for each layout, as vw and vh depend on
    // the window's size.
    void layout(double width, double height) override {
        boxes_.reset();
        display_list_.clear();
        if (!document_) return;
        styles_ = css::compute_styles(*document_, style_sheets_, width, height);
        boxes_ = layout::build_box_tree(*document_, styles_);
        display_list_.clear();
        if (!boxes_) return;
        layout::layout_tree(*boxes_, width, height);
        display_list_ = paint::paint_tree(*boxes_, width, height);
    }

    double height() const override {
        return boxes_ ? boxes_->y + boxes_->height + boxes_->margin[css::kBottom] : 0;
    }

    const paint::DisplayList& display_list() const override { return display_list_; }

    void click(double x, double y) override {
        if (!boxes_) return;
        const dom::Element* link = layout::link_at(*boxes_, x, y);
        if (!link) return;
        auto url = net::parse_url(*link->attribute(U"href"), &document_->url());
        if (url) navigate(*url);
    }

private:
    void load(const net::Url& url) {
        try {
            net::Response response = net::fetch(url);
            std::u32string input = html::input_stream(response.header("Content-Type"), response.body);
            document_ = html::parse(std::move(input), response.url);
        } catch (const std::runtime_error& e) {
            document_ = html::parse(error_page(e.what()), url);
        }
        std::u32string title = document_->title();
        platform::set_title(title.empty() ? url.serialise() : util::utf8_encode(title));
        style_sheets_ = load_style_sheets(*document_);
        platform::page_changed();
    }

    // The page's style sheets in tree order: each <style>'s text, and
    // each <link rel=stylesheet>, fetched now and waited for. One that
    // fails to load is skipped.
    static std::vector<css::StyleSheet> load_style_sheets(const dom::Document& document) {
        std::vector<css::StyleSheet> sheets;
        std::vector<const dom::Node*> stack{&document};
        while (!stack.empty()) {
            const dom::Node* node = stack.back();
            stack.pop_back();
            for (auto it = node->children().rbegin(); it != node->children().rend(); ++it) stack.push_back(*it);
            const dom::Element* e = node->as_element();
            if (!e) continue;
            if (e->is_html(U"style")) {
                std::u32string text;
                for (const dom::Node* child : e->children())
                    if (child->type() == dom::Node::Type::Text) text += static_cast<const dom::Text*>(child)->data;
                sheets.push_back(css::make_style_sheet(text, css::Origin::Author));
            } else if (e->is_html(U"link") && has_token(e->attribute(U"rel").value_or(U""), U"stylesheet")) {
                auto href = e->attribute(U"href");
                auto url = href ? net::parse_url(*href, &document.url()) : std::nullopt;
                if (!url) continue;
                try {
                    net::Response response = net::fetch(*url);
                    if (response.status < 200 || response.status > 299) continue;
                    std::string_view body = response.body;
                    if (body.starts_with("\xEF\xBB\xBF")) body.remove_prefix(3);
                    sheets.push_back(css::make_style_sheet(util::utf8_decode(body), css::Origin::Author));
                } catch (const net::NetworkError&) {
                }
            }
        }
        return sheets;
    }

    // Whether a space-separated attribute value has a token, ignoring
    // ASCII case, as rel's are compared.
    static bool has_token(const std::u32string& value, std::u32string_view token) {
        size_t start = 0;
        while (start < value.size()) {
            size_t end = value.find_first_of(U" \t\n\f\r", start);
            if (end == std::u32string::npos) end = value.size();
            std::u32string_view word(value.data() + start, end - start);
            if (word.size() == token.size() &&
                std::equal(word.begin(), word.end(), token.begin(), [](char32_t a, char32_t b) {
                    auto lower = [](char32_t c) { return c >= 'A' && c <= 'Z' ? c + 0x20 : c; };
                    return lower(a) == lower(b);
                }))
                return true;
            start = end + 1;
        }
        return false;
    }

    // As Chrome shows an error page in the tab, here the error is the page.
    static std::u32string error_page(const std::string& message) {
        std::u32string escaped;
        for (char32_t c : util::utf8_decode(message)) {
            if (c == '&')
                escaped += U"&amp;";
            else if (c == '<')
                escaped += U"&lt;";
            else
                escaped += c;
        }
        return U"<!doctype html><title>Can't load the page</title><p>tinybrowser: " + escaped;
    }

    std::vector<net::Url> history_;
    size_t index_ = 0;
    std::unique_ptr<dom::Document> document_;
    std::vector<css::StyleSheet> style_sheets_;
    css::StyleMap styles_;
    std::unique_ptr<layout::BlockBox> boxes_;
    paint::DisplayList display_list_;
};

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
    Browser browser;
    browser.navigate(*url);
    platform::run(browser);
    return 0;
}
