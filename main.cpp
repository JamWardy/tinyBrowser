// tinybrowser URL: opens a window on the page.

#include <cstdio>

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

    void layout(double width) override {
        if (!boxes_) {
            display_list_.clear();
            return;
        }
        layout::layout_tree(*boxes_, width);
        display_list_ = paint::paint_tree(*boxes_);
    }

    double height() const override { return boxes_ ? boxes_->height : 0; }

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
        boxes_ = layout::build_box_tree(*document_);
        platform::page_changed();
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
