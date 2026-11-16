// The HTML spec's tree construction, section 13.2.6, with its names.
// Each insertion mode is a function, in the spec's order, and each
// branch in it one of the spec's entries for that mode, in its order,
// since the first match wins. Parse errors aren't reported.

#include "html/tree_builder.h"

#include "forms/elements.h"

#include <algorithm>
#include <initializer_list>
#include <string_view>

#include "html/tokeniser.h"

namespace html {

namespace {

using dom::Element;
using dom::Namespace;
using Names = std::initializer_list<std::u32string_view>;

bool one_of(std::u32string_view s, Names names) {
    return std::find(names.begin(), names.end(), s) != names.end();
}

char32_t ascii_lower(char32_t c) { return c >= 'A' && c <= 'Z' ? c + 0x20 : c; }

bool ascii_iequals(std::u32string_view a, std::u32string_view b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); i++)
        if (ascii_lower(a[i]) != ascii_lower(b[i])) return false;
    return true;
}

bool ascii_istarts_with(std::u32string_view s, std::u32string_view prefix) {
    return s.size() >= prefix.size() && ascii_iequals(s.substr(0, prefix.size()), prefix);
}

bool is_whitespace(char32_t c) { return c == '\t' || c == '\n' || c == '\f' || c == '\r' || c == ' '; }

const StartTag* as_start(const Token& t) { return std::get_if<StartTag>(&t); }
const EndTag* as_end(const Token& t) { return std::get_if<EndTag>(&t); }
const Character* as_char(const Token& t) { return std::get_if<Character>(&t); }
bool is_eof(const Token& t) { return std::holds_alternative<EndOfFile>(t); }
bool is_comment(const Token& t) { return std::holds_alternative<Comment>(t); }
bool is_pi(const Token& t) { return std::holds_alternative<ProcessingInstruction>(t); }
bool is_doctype(const Token& t) { return std::holds_alternative<Doctype>(t); }

bool start_is(const Token& t, Names names) {
    auto* s = as_start(t);
    return s && one_of(s->name, names);
}
bool end_is(const Token& t, Names names) {
    auto* e = as_end(t);
    return e && one_of(e->name, names);
}
bool is_whitespace_char(const Token& t) {
    auto* c = as_char(t);
    return c && is_whitespace(c->c);
}

std::optional<std::u32string> token_attribute(const Tag& tag, std::u32string_view name) {
    for (const auto& a : tag.attributes)
        if (a.name == name) return a.value;
    return std::nullopt;
}

bool is_special(const Element* e) {
    switch (e->ns()) {
    case Namespace::Html:
        return one_of(e->local_name(),
                      {U"address", U"applet", U"area", U"article", U"aside", U"base", U"basefont",
                       U"bgsound", U"blockquote", U"body", U"br", U"button", U"caption", U"center",
                       U"col", U"colgroup", U"dd", U"details", U"dir", U"div", U"dl", U"dt",
                       U"embed", U"fieldset", U"figcaption", U"figure", U"footer", U"form",
                       U"frame", U"frameset", U"h1", U"h2", U"h3", U"h4", U"h5", U"h6", U"head",
                       U"header", U"hgroup", U"hr", U"html", U"iframe", U"img", U"input",
                       U"keygen", U"li", U"link", U"listing", U"main", U"marquee", U"menu",
                       U"meta", U"nav", U"noembed", U"noframes", U"noscript", U"object", U"ol",
                       U"p", U"param", U"plaintext", U"pre", U"script", U"search", U"section",
                       U"select", U"source", U"style", U"summary", U"table", U"tbody", U"td",
                       U"template", U"textarea", U"tfoot", U"th", U"thead", U"title", U"tr",
                       U"track", U"ul", U"wbr", U"xmp"});
    case Namespace::MathMl:
        return one_of(e->local_name(), {U"mi", U"mo", U"mn", U"ms", U"mtext", U"annotation-xml"});
    case Namespace::Svg:
        return one_of(e->local_name(), {U"foreignObject", U"desc", U"title"});
    default:
        return false;
    }
}

bool is_mathml_text_integration_point(const Element* e) {
    return e->ns() == Namespace::MathMl &&
           one_of(e->local_name(), {U"mi", U"mo", U"mn", U"ms", U"mtext"});
}

bool is_html_integration_point(const Element* e) {
    if (e->ns() == Namespace::MathMl && e->local_name() == U"annotation-xml") {
        auto encoding = e->attribute(U"encoding");
        return encoding && (ascii_iequals(*encoding, U"text/html") ||
                            ascii_iequals(*encoding, U"application/xhtml+xml"));
    }
    return e->ns() == Namespace::Svg && one_of(e->local_name(), {U"foreignObject", U"desc", U"title"});
}

// The spec's tables for fixing the case of SVG and MathML names, which
// the tokeniser lowercased.
constexpr std::pair<std::u32string_view, std::u32string_view> kSvgTagNames[] = {
    {U"altglyph", U"altGlyph"}, {U"altglyphdef", U"altGlyphDef"}, {U"altglyphitem", U"altGlyphItem"},
    {U"animatecolor", U"animateColor"}, {U"animatemotion", U"animateMotion"},
    {U"animatetransform", U"animateTransform"}, {U"clippath", U"clipPath"}, {U"feblend", U"feBlend"},
    {U"fecolormatrix", U"feColorMatrix"}, {U"fecomponenttransfer", U"feComponentTransfer"},
    {U"fecomposite", U"feComposite"}, {U"feconvolvematrix", U"feConvolveMatrix"},
    {U"fediffuselighting", U"feDiffuseLighting"}, {U"fedisplacementmap", U"feDisplacementMap"},
    {U"fedistantlight", U"feDistantLight"}, {U"fedropshadow", U"feDropShadow"}, {U"feflood", U"feFlood"},
    {U"fefunca", U"feFuncA"}, {U"fefuncb", U"feFuncB"}, {U"fefuncg", U"feFuncG"}, {U"fefuncr", U"feFuncR"},
    {U"fegaussianblur", U"feGaussianBlur"}, {U"feimage", U"feImage"}, {U"femerge", U"feMerge"},
    {U"femergenode", U"feMergeNode"}, {U"femorphology", U"feMorphology"}, {U"feoffset", U"feOffset"},
    {U"fepointlight", U"fePointLight"}, {U"fespecularlighting", U"feSpecularLighting"},
    {U"fespotlight", U"feSpotLight"}, {U"fetile", U"feTile"}, {U"feturbulence", U"feTurbulence"},
    {U"foreignobject", U"foreignObject"}, {U"glyphref", U"glyphRef"},
    {U"lineargradient", U"linearGradient"}, {U"radialgradient", U"radialGradient"},
    {U"textpath", U"textPath"},
};

constexpr std::pair<std::u32string_view, std::u32string_view> kSvgAttributeNames[] = {
    {U"attributename", U"attributeName"}, {U"attributetype", U"attributeType"},
    {U"basefrequency", U"baseFrequency"}, {U"baseprofile", U"baseProfile"}, {U"calcmode", U"calcMode"},
    {U"clippathunits", U"clipPathUnits"}, {U"diffuseconstant", U"diffuseConstant"},
    {U"edgemode", U"edgeMode"}, {U"filterunits", U"filterUnits"}, {U"glyphref", U"glyphRef"},
    {U"gradienttransform", U"gradientTransform"}, {U"gradientunits", U"gradientUnits"},
    {U"kernelmatrix", U"kernelMatrix"}, {U"kernelunitlength", U"kernelUnitLength"},
    {U"keypoints", U"keyPoints"}, {U"keysplines", U"keySplines"}, {U"keytimes", U"keyTimes"},
    {U"lengthadjust", U"lengthAdjust"}, {U"limitingconeangle", U"limitingConeAngle"},
    {U"markerheight", U"markerHeight"}, {U"markerunits", U"markerUnits"},
    {U"markerwidth", U"markerWidth"}, {U"maskcontentunits", U"maskContentUnits"},
    {U"maskunits", U"maskUnits"}, {U"numoctaves", U"numOctaves"}, {U"pathlength", U"pathLength"},
    {U"patterncontentunits", U"patternContentUnits"}, {U"patterntransform", U"patternTransform"},
    {U"patternunits", U"patternUnits"}, {U"pointsatx", U"pointsAtX"}, {U"pointsaty", U"pointsAtY"},
    {U"pointsatz", U"pointsAtZ"}, {U"preservealpha", U"preserveAlpha"},
    {U"preserveaspectratio", U"preserveAspectRatio"}, {U"primitiveunits", U"primitiveUnits"},
    {U"refx", U"refX"}, {U"refy", U"refY"}, {U"repeatcount", U"repeatCount"},
    {U"repeatdur", U"repeatDur"}, {U"requiredextensions", U"requiredExtensions"},
    {U"requiredfeatures", U"requiredFeatures"}, {U"specularconstant", U"specularConstant"},
    {U"specularexponent", U"specularExponent"}, {U"spreadmethod", U"spreadMethod"},
    {U"startoffset", U"startOffset"}, {U"stddeviation", U"stdDeviation"},
    {U"stitchtiles", U"stitchTiles"}, {U"surfacescale", U"surfaceScale"},
    {U"systemlanguage", U"systemLanguage"}, {U"tablevalues", U"tableValues"},
    {U"targetx", U"targetX"}, {U"targety", U"targetY"}, {U"textlength", U"textLength"},
    {U"viewbox", U"viewBox"}, {U"viewtarget", U"viewTarget"},
    {U"xchannelselector", U"xChannelSelector"}, {U"ychannelselector", U"yChannelSelector"},
    {U"zoomandpan", U"zoomAndPan"},
};

struct ForeignAttribute {
    std::u32string_view name;
    std::u32string_view prefix;
    std::u32string_view local_name;
    Namespace ns;
};
constexpr ForeignAttribute kForeignAttributes[] = {
    {U"xlink:actuate", U"xlink", U"actuate", Namespace::XLink},
    {U"xlink:arcrole", U"xlink", U"arcrole", Namespace::XLink},
    {U"xlink:href", U"xlink", U"href", Namespace::XLink},
    {U"xlink:role", U"xlink", U"role", Namespace::XLink},
    {U"xlink:show", U"xlink", U"show", Namespace::XLink},
    {U"xlink:title", U"xlink", U"title", Namespace::XLink},
    {U"xlink:type", U"xlink", U"type", Namespace::XLink},
    {U"xml:lang", U"xml", U"lang", Namespace::Xml},
    {U"xml:space", U"xml", U"space", Namespace::Xml},
    {U"xmlns", U"", U"xmlns", Namespace::Xmlns},
    {U"xmlns:xlink", U"xmlns", U"xlink", Namespace::Xmlns},
};

std::vector<dom::Attribute> plain_attributes(const Tag& tag) {
    std::vector<dom::Attribute> out;
    for (const auto& a : tag.attributes) out.push_back({Namespace::None, U"", a.name, a.value});
    return out;
}

// The adjustments for a foreign element's attributes: MathML's or SVG's
// case, then the namespaced ones.
std::vector<dom::Attribute> foreign_attributes(const Tag& tag, Namespace ns) {
    std::vector<dom::Attribute> out = plain_attributes(tag);
    for (auto& a : out) {
        if (ns == Namespace::MathMl && a.local_name == U"definitionurl") a.local_name = U"definitionURL";
        if (ns == Namespace::Svg) {
            for (auto [from, to] : kSvgAttributeNames)
                if (a.local_name == from) a.local_name = to;
        }
        for (const auto& f : kForeignAttributes) {
            if (a.local_name == f.name) {
                a.ns = f.ns;
                a.prefix = f.prefix;
                a.local_name = f.local_name;
            }
        }
    }
    return out;
}

// The DOCTYPEs that put a page in quirks mode, as the "initial"
// insertion mode lists them.
constexpr std::u32string_view kQuirksPublicIdPrefixes[] = {
    U"+//Silmaril//dtd html Pro v0r11 19970101//", U"-//AS//DTD HTML 3.0 asWedit + extensions//",
    U"-//AdvaSoft Ltd//DTD HTML 3.0 asWedit + extensions//", U"-//IETF//DTD HTML 2.0 Level 1//",
    U"-//IETF//DTD HTML 2.0 Level 2//", U"-//IETF//DTD HTML 2.0 Strict Level 1//",
    U"-//IETF//DTD HTML 2.0 Strict Level 2//", U"-//IETF//DTD HTML 2.0 Strict//",
    U"-//IETF//DTD HTML 2.0//", U"-//IETF//DTD HTML 2.1E//", U"-//IETF//DTD HTML 3.0//",
    U"-//IETF//DTD HTML 3.2 Final//", U"-//IETF//DTD HTML 3.2//", U"-//IETF//DTD HTML 3//",
    U"-//IETF//DTD HTML Level 0//", U"-//IETF//DTD HTML Level 1//", U"-//IETF//DTD HTML Level 2//",
    U"-//IETF//DTD HTML Level 3//", U"-//IETF//DTD HTML Strict Level 0//",
    U"-//IETF//DTD HTML Strict Level 1//", U"-//IETF//DTD HTML Strict Level 2//",
    U"-//IETF//DTD HTML Strict Level 3//", U"-//IETF//DTD HTML Strict//", U"-//IETF//DTD HTML//",
    U"-//Metrius//DTD Metrius Presentational//",
    U"-//Microsoft//DTD Internet Explorer 2.0 HTML Strict//",
    U"-//Microsoft//DTD Internet Explorer 2.0 HTML//",
    U"-//Microsoft//DTD Internet Explorer 2.0 Tables//",
    U"-//Microsoft//DTD Internet Explorer 3.0 HTML Strict//",
    U"-//Microsoft//DTD Internet Explorer 3.0 HTML//",
    U"-//Microsoft//DTD Internet Explorer 3.0 Tables//", U"-//Netscape Comm. Corp.//DTD HTML//",
    U"-//Netscape Comm. Corp.//DTD Strict HTML//", U"-//O'Reilly and Associates//DTD HTML 2.0//",
    U"-//O'Reilly and Associates//DTD HTML Extended 1.0//",
    U"-//O'Reilly and Associates//DTD HTML Extended Relaxed 1.0//",
    U"-//SQ//DTD HTML 2.0 HoTMetaL + extensions//",
    U"-//SoftQuad Software//DTD HoTMetaL PRO 6.0::19990601::extensions to HTML 4.0//",
    U"-//SoftQuad//DTD HoTMetaL PRO 4.0::19971010::extensions to HTML 4.0//",
    U"-//Spyglass//DTD HTML 2.0 Extended//", U"-//Sun Microsystems Corp.//DTD HotJava HTML//",
    U"-//Sun Microsystems Corp.//DTD HotJava Strict HTML//", U"-//W3C//DTD HTML 3 1995-03-24//",
    U"-//W3C//DTD HTML 3.2 Draft//", U"-//W3C//DTD HTML 3.2 Final//", U"-//W3C//DTD HTML 3.2//",
    U"-//W3C//DTD HTML 3.2S Draft//", U"-//W3C//DTD HTML 4.0 Frameset//",
    U"-//W3C//DTD HTML 4.0 Transitional//", U"-//W3C//DTD HTML Experimental 19960712//",
    U"-//W3C//DTD HTML Experimental 970421//", U"-//W3C//DTD W3 HTML//", U"-//W3O//DTD W3 HTML 3.0//",
    U"-//WebTechs//DTD Mozilla HTML 2.0//", U"-//WebTechs//DTD Mozilla HTML//",
};

dom::Document::Mode doctype_mode(const Doctype& d) {
    using Mode = dom::Document::Mode;
    const std::u32string pub = d.public_id.value_or(U"");
    const std::u32string sys = d.system_id.value_or(U"");
    const bool system_missing_or_empty = !d.system_id || d.system_id->empty();

    if (d.force_quirks || d.name != U"html") return Mode::Quirks;
    if (d.public_id && (ascii_iequals(pub, U"-//W3O//DTD W3 HTML Strict 3.0//EN//") ||
                        ascii_iequals(pub, U"-/W3C/DTD HTML 4.0 Transitional/EN") ||
                        ascii_iequals(pub, U"HTML")))
        return Mode::Quirks;
    if (d.system_id && ascii_iequals(sys, U"http://www.ibm.com/data/dtd/v11/ibmxhtml1-transitional.dtd"))
        return Mode::Quirks;
    if (d.public_id) {
        for (auto prefix : kQuirksPublicIdPrefixes)
            if (ascii_istarts_with(pub, prefix)) return Mode::Quirks;
    }
    bool html401 = d.public_id && (ascii_istarts_with(pub, U"-//W3C//DTD HTML 4.01 Frameset//") ||
                                   ascii_istarts_with(pub, U"-//W3C//DTD HTML 4.01 Transitional//"));
    if (html401 && system_missing_or_empty) return Mode::Quirks;
    if (d.public_id && (ascii_istarts_with(pub, U"-//W3C//DTD XHTML 1.0 Frameset//") ||
                        ascii_istarts_with(pub, U"-//W3C//DTD XHTML 1.0 Transitional//")))
        return Mode::LimitedQuirks;
    if (html401) return Mode::LimitedQuirks;
    return Mode::NoQuirks;
}

class TreeBuilder {
public:
    TreeBuilder(dom::Document& document, Tokeniser& tokeniser, ParseHooks* hooks = nullptr)
        : doc_(document), tokeniser_(tokeniser), hooks_(hooks), scripting_(hooks != nullptr) {}

    // The fragment case (13.4): parsing as if inside a context element.
    void start_fragment(Element* context, Element* root) {
        context_ = context;
        scripting_ = true;
        open_.push_back(root);
        if (context->is_html(U"template")) template_modes_.push_back(Mode::InTemplate);
        reset_insertion_mode();
        for (dom::Node* n = context; n; n = n->parent())
            if (Element* e = n->as_element(); e && e->is_html(U"form")) {
                form_ = e;
                break;
            }
    }

    void run() {
        while (!stopped_) {
            Element* adjusted = adjusted_current();
            tokeniser_.set_in_foreign_content(adjusted && adjusted->ns() != Namespace::Html);
            Token token = tokeniser_.next();
            bool eof = is_eof(token);
            dispatch(token);
            if (eof) stopped_ = true;  // every mode stops at the end; this makes sure
        }
    }

private:
    enum class Mode {
        Initial,
        BeforeHtml,
        BeforeHead,
        InHead,
        InHeadNoscript,
        AfterHead,
        InBody,
        Text,
        InTable,
        InTableText,
        InCaption,
        InColumnGroup,
        InTableBody,
        InRow,
        InCell,
        InTemplate,
        AfterBody,
        InFrameset,
        AfterFrameset,
        AfterAfterBody,
        AfterAfterFrameset,
    };

    // Where a node goes: before `before` in `parent`, or at its end.
    struct Location {
        dom::Node* parent;
        dom::Node* before;
    };

    // An entry in the list of active formatting elements, with the token
    // it was made from, to make it again; a null element is a marker.
    struct Formatting {
        Element* element;
        StartTag token;
    };

    enum class Scope { Default, ListItem, Button, Table };

    // ---- The dispatcher -------------------------------------------------

    void dispatch(Token& token) {
        if (skip_next_newline_) {
            skip_next_newline_ = false;
            if (auto* c = as_char(token); c && c->c == '\n') return;
        }
        Element* node = adjusted_current();
        auto* start = as_start(token);
        if (!node || node->ns() == Namespace::Html ||
            (is_mathml_text_integration_point(node) && start && start->name != U"mglyph" &&
             start->name != U"malignmark") ||
            (is_mathml_text_integration_point(node) && as_char(token)) ||
            (node->ns() == Namespace::MathMl && node->local_name() == U"annotation-xml" && start &&
             start->name == U"svg") ||
            (is_html_integration_point(node) && (start || as_char(token))) || is_eof(token)) {
            process(mode_, token);
        } else {
            in_foreign_content(token);
        }
    }

    void process(Mode mode, Token& t) {
        switch (mode) {
        case Mode::Initial: return initial(t);
        case Mode::BeforeHtml: return before_html(t);
        case Mode::BeforeHead: return before_head(t);
        case Mode::InHead: return in_head(t);
        case Mode::InHeadNoscript: return in_head_noscript(t);
        case Mode::AfterHead: return after_head(t);
        case Mode::InBody: return in_body(t);
        case Mode::Text: return text(t);
        case Mode::InTable: return in_table(t);
        case Mode::InTableText: return in_table_text(t);
        case Mode::InCaption: return in_caption(t);
        case Mode::InColumnGroup: return in_column_group(t);
        case Mode::InTableBody: return in_table_body(t);
        case Mode::InRow: return in_row(t);
        case Mode::InCell: return in_cell(t);
        case Mode::InTemplate: return in_template(t);
        case Mode::AfterBody: return after_body(t);
        case Mode::InFrameset: return in_frameset(t);
        case Mode::AfterFrameset: return after_frameset(t);
        case Mode::AfterAfterBody: return after_after_body(t);
        case Mode::AfterAfterFrameset: return after_after_frameset(t);
        }
    }

    void reprocess(Token& t) { dispatch(t); }

    // ---- Creating and inserting nodes ----------------------------------

    Element* current() const { return open_.back(); }
    // The adjusted current node: the context element when parsing a
    // fragment with only the root open.
    Element* adjusted_current() const {
        if (open_.empty()) return nullptr;
        if (context_ && open_.size() == 1) return context_;
        return open_.back();
    }

    Location appropriate_place(dom::Node* override_target = nullptr) {
        Location location{override_target ? override_target : current(), nullptr};
        Element* target = location.parent->as_element();
        if (foster_parenting_ && target &&
            (target->is_html(U"table") || target->is_html(U"tbody") || target->is_html(U"tfoot") ||
             target->is_html(U"thead") || target->is_html(U"tr"))) {
            int last = -1;
            for (int i = static_cast<int>(open_.size()) - 1; i >= 0; i--) {
                if (open_[i]->is_html(U"template") || open_[i]->is_html(U"table")) {
                    last = i;
                    break;
                }
            }
            if (last < 0) {
                location = {open_[0], nullptr};
            } else if (open_[last]->is_html(U"template")) {
                location = {open_[last], nullptr};
            } else if (open_[last]->parent()) {
                location = {open_[last]->parent(), open_[last]};
            } else {
                location = {open_[last - 1], nullptr};
            }
        }
        if (Element* e = location.parent->as_element(); e && e->is_html(U"template"))
            return {e->template_contents(), nullptr};
        return location;
    }

    Element* create_element(const std::u32string& name, Namespace ns, std::vector<dom::Attribute> attributes) {
        Element* element = forms::create_element(doc_, ns, name);
        for (auto& a : attributes) element->append_attribute(std::move(a));
        forms::element_created(*element);
        // A form control the parser makes inside a form belongs to it,
        // unless a form attribute says otherwise.
        if (auto* control = dynamic_cast<forms::Control*>(element);
            control && form_ && !template_on_stack() && !control->has_attribute(U"form"))
            control->set_parser_form(static_cast<forms::FormElement*>(form_));
        if (element->is_html(U"template")) element->set_template_contents(doc_.create<dom::DocumentFragment>());
        return element;
    }

    Element* create_html_element(const Tag& tag) {
        return create_element(tag.name, Namespace::Html, plain_attributes(tag));
    }

    void insert_at(Location location, dom::Node* node) {
        if (node->parent() || node->is_inclusive_ancestor_of(location.parent)) return;
        if (location.parent->type() == dom::Node::Type::Document &&
            static_cast<dom::Document*>(location.parent)->document_element() && node->as_element())
            return;
        location.parent->insert_before(node, location.before);
    }

    Element* insert_element(Element* element) {
        insert_at(appropriate_place(), element);
        open_.push_back(element);
        return element;
    }

    Element* insert_html_element(const Tag& tag) { return insert_element(create_html_element(tag)); }

    Element* insert_html_element(std::u32string name) {
        StartTag tag;
        tag.name = std::move(name);
        return insert_html_element(tag);
    }

    Element* insert_foreign_element(const Tag& tag, Namespace ns) {
        return insert_element(create_element(tag.name, ns, foreign_attributes(tag, ns)));
    }

    void insert_character(char32_t c) {
        Location location = appropriate_place();
        if (location.parent->type() == dom::Node::Type::Document) return;
        dom::Node* previous = location.before ? location.before->previous_sibling() : location.parent->last_child();
        if (previous && previous->type() == dom::Node::Type::Text)
            static_cast<dom::Text*>(previous)->data += c;
        else
            location.parent->insert_before(doc_.create<dom::Text>(std::u32string(1, c)), location.before);
    }

    void insert_comment(const Token& t, std::optional<Location> location = std::nullopt) {
        Location at = location ? *location : appropriate_place();
        at.parent->insert_before(doc_.create<dom::Comment>(std::get<Comment>(t).data), at.before);
    }

    void insert_processing_instruction(const Token& t, std::optional<Location> location = std::nullopt) {
        const auto& pi = std::get<ProcessingInstruction>(t);
        Location at = location ? *location : appropriate_place();
        at.parent->insert_before(doc_.create<dom::ProcessingInstruction>(pi.target, pi.data), at.before);
    }

    // The generic raw text and RCDATA element parsing algorithms.
    void parse_text_only_element(const Tag& tag, Tokeniser::State state) {
        insert_html_element(tag);
        tokeniser_.set_state(state);
        original_mode_ = mode_;
        mode_ = Mode::Text;
    }

    // ---- The stack of open elements -------------------------------------

    void pop() { open_.pop_back(); }

    bool on_stack(const Element* e) const { return std::find(open_.begin(), open_.end(), e) != open_.end(); }

    void remove_from_stack(const Element* e) {
        auto it = std::find(open_.begin(), open_.end(), e);
        if (it != open_.end()) open_.erase(it);
    }

    bool template_on_stack() const {
        return std::any_of(open_.begin(), open_.end(), [](Element* e) { return e->is_html(U"template"); });
    }

    static bool is_scope_boundary(const Element* e, Scope scope) {
        if (scope == Scope::Table)
            return e->is_html(U"html") || e->is_html(U"table") || e->is_html(U"template");
        bool boundary =
            (e->ns() == Namespace::Html &&
             one_of(e->local_name(), {U"applet", U"caption", U"html", U"table", U"td", U"th",
                                      U"marquee", U"object", U"select", U"template"})) ||
            (e->ns() == Namespace::MathMl &&
             one_of(e->local_name(), {U"mi", U"mo", U"mn", U"ms", U"mtext", U"annotation-xml"})) ||
            (e->ns() == Namespace::Svg && one_of(e->local_name(), {U"foreignObject", U"desc", U"title"}));
        if (boundary) return true;
        if (scope == Scope::ListItem) return e->is_html(U"ol") || e->is_html(U"ul");
        if (scope == Scope::Button) return e->is_html(U"button");
        return false;
    }

    template <typename Match>
    bool in_scope(Match match, Scope scope) const {
        for (auto it = open_.rbegin(); it != open_.rend(); ++it) {
            if (match(*it)) return true;
            if (is_scope_boundary(*it, scope)) return false;
        }
        return false;
    }

    // Whether an HTML element with one of these names is in scope.
    bool has_in_scope(Names names, Scope scope = Scope::Default) const {
        return in_scope([&](Element* e) { return e->ns() == Namespace::Html && one_of(e->local_name(), names); },
                        scope);
    }
    bool has_in_scope(std::u32string_view name, Scope scope = Scope::Default) const {
        return has_in_scope({name}, scope);
    }
    bool has_element_in_scope(const Element* element) const {
        return in_scope([&](Element* e) { return e == element; }, Scope::Default);
    }

    void pop_until(Names names) {
        while (!open_.empty()) {
            Element* e = current();
            pop();
            if (e->ns() == Namespace::Html && one_of(e->local_name(), names)) return;
        }
    }
    void pop_until(std::u32string_view name) { pop_until({name}); }
    void pop_until(const Element* element) {
        while (!open_.empty()) {
            Element* e = current();
            pop();
            if (e == element) return;
        }
    }

    bool current_is_html(Names names) const {
        return current()->ns() == Namespace::Html && one_of(current()->local_name(), names);
    }

    void generate_implied_end_tags(std::u32string_view except = U"") {
        while (current_is_html({U"dd", U"dt", U"li", U"optgroup", U"option", U"p", U"rb", U"rp", U"rt",
                                U"rtc"}) &&
               current()->local_name() != except)
            pop();
    }

    void generate_all_implied_end_tags_thoroughly() {
        while (current_is_html({U"caption", U"colgroup", U"dd", U"dt", U"li", U"optgroup", U"option", U"p",
                                U"rb", U"rp", U"rt", U"rtc", U"tbody", U"td", U"tfoot", U"th", U"thead",
                                U"tr"}))
            pop();
    }

    void close_p() {
        generate_implied_end_tags(U"p");
        pop_until(U"p");
    }

    void clear_stack_back_to(Names names) {
        while (!current_is_html(names)) pop();
    }

    void reset_insertion_mode() {
        for (int i = static_cast<int>(open_.size()) - 1; i >= 0; i--) {
            Element* node = open_[i];
            bool last = i == 0;
            if (last && context_) node = context_;
            if ((node->is_html(U"td") || node->is_html(U"th")) && !last) {
                mode_ = Mode::InCell;
            } else if (node->is_html(U"tr")) {
                mode_ = Mode::InRow;
            } else if (node->is_html(U"tbody") || node->is_html(U"thead") || node->is_html(U"tfoot")) {
                mode_ = Mode::InTableBody;
            } else if (node->is_html(U"caption")) {
                mode_ = Mode::InCaption;
            } else if (node->is_html(U"colgroup")) {
                mode_ = Mode::InColumnGroup;
            } else if (node->is_html(U"table")) {
                mode_ = Mode::InTable;
            } else if (node->is_html(U"template")) {
                mode_ = template_modes_.back();
            } else if (node->is_html(U"head") && !last) {
                mode_ = Mode::InHead;
            } else if (node->is_html(U"body")) {
                mode_ = Mode::InBody;
            } else if (node->is_html(U"frameset")) {
                mode_ = Mode::InFrameset;
            } else if (node->is_html(U"html")) {
                mode_ = head_ ? Mode::AfterHead : Mode::BeforeHead;
            } else if (last) {
                mode_ = Mode::InBody;
            } else {
                continue;
            }
            return;
        }
    }

    // ---- The list of active formatting elements -------------------------

    void insert_marker() { active_.push_back({nullptr, {}}); }

    int formatting_index(const Element* e) const {
        for (int i = static_cast<int>(active_.size()) - 1; i >= 0; i--)
            if (active_[i].element == e) return i;
        return -1;
    }

    static bool same_attributes(const Tag& a, const Tag& b) {
        if (a.attributes.size() != b.attributes.size()) return false;
        for (const auto& x : a.attributes) {
            auto value = token_attribute(b, x.name);
            if (!value || *value != x.value) return false;
        }
        return true;
    }

    void push_formatting(Element* element, const StartTag& token) {
        // The Noah's Ark clause: at most three alike since the last marker.
        int alike = 0, earliest = -1;
        for (int i = static_cast<int>(active_.size()) - 1; i >= 0 && active_[i].element; i--) {
            const Formatting& f = active_[i];
            if (f.element->local_name() == element->local_name() && f.element->ns() == element->ns() &&
                same_attributes(f.token, token)) {
                alike++;
                earliest = i;
            }
        }
        if (alike >= 3) active_.erase(active_.begin() + earliest);
        active_.push_back({element, token});
    }

    void reconstruct_active_formatting_elements() {
        if (active_.empty()) return;
        auto open_or_marker = [&](const Formatting& f) { return !f.element || on_stack(f.element); };
        if (open_or_marker(active_.back())) return;
        size_t i = active_.size() - 1;
        // Rewind to just after the last entry that's a marker or open.
        while (i > 0 && !open_or_marker(active_[i - 1])) i--;
        // Advance and create.
        for (; i < active_.size(); i++) {
            Element* element = insert_html_element(active_[i].token);
            active_[i].element = element;
        }
    }

    void clear_active_formatting_to_last_marker() {
        while (!active_.empty()) {
            bool marker = !active_.back().element;
            active_.pop_back();
            if (marker) return;
        }
    }

    // The adoption agency algorithm; true if the caller should act as for
    // "any other end tag".
    bool adoption_agency(const Tag& token) {
        const std::u32string& subject = token.name;
        if (current()->is_html(subject) && formatting_index(current()) < 0) {
            pop();
            return false;
        }
        for (int outer = 0; outer < 8; outer++) {
            int fi = -1;
            for (int i = static_cast<int>(active_.size()) - 1; i >= 0 && active_[i].element; i--) {
                if (active_[i].element->local_name() == subject) {
                    fi = i;
                    break;
                }
            }
            if (fi < 0) return true;
            Element* formatting_element = active_[fi].element;
            if (!on_stack(formatting_element)) {
                active_.erase(active_.begin() + fi);
                return false;
            }
            if (!has_element_in_scope(formatting_element)) return false;

            size_t fe_pos = std::find(open_.begin(), open_.end(), formatting_element) - open_.begin();
            Element* furthest_block = nullptr;
            for (size_t j = fe_pos + 1; j < open_.size(); j++) {
                if (is_special(open_[j])) {
                    furthest_block = open_[j];
                    break;
                }
            }
            if (!furthest_block) {
                pop_until(formatting_element);
                active_.erase(active_.begin() + formatting_index(formatting_element));
                return false;
            }

            Element* common_ancestor = open_[fe_pos - 1];
            int bookmark = fi;
            Element* node = furthest_block;
            Element* last_node = furthest_block;
            int node_pos = std::find(open_.begin(), open_.end(), furthest_block) - open_.begin();
            for (int inner = 1;; inner++) {
                node_pos--;
                node = open_[node_pos];
                if (node == formatting_element) break;
                int ni = formatting_index(node);
                if (inner > 3 && ni >= 0) {
                    active_.erase(active_.begin() + ni);
                    if (ni < bookmark) bookmark--;
                    ni = -1;
                }
                if (ni < 0) {
                    open_.erase(open_.begin() + node_pos);
                    continue;
                }
                Element* replacement = create_html_element(active_[ni].token);
                active_[ni].element = replacement;
                open_[node_pos] = replacement;
                node = replacement;
                if (last_node == furthest_block) bookmark = ni + 1;
                if (last_node->parent()) last_node->parent()->remove_child(last_node);
                node->append_child(last_node);
                last_node = node;
            }

            if (last_node->parent()) last_node->parent()->remove_child(last_node);
            insert_at(appropriate_place(common_ancestor), last_node);

            int fi_now = formatting_index(formatting_element);
            Element* new_element = create_html_element(active_[fi_now].token);
            StartTag new_token = active_[fi_now].token;
            while (!furthest_block->children().empty()) {
                dom::Node* child = furthest_block->children().front();
                furthest_block->remove_child(child);
                new_element->append_child(child);
            }
            furthest_block->append_child(new_element);

            active_.erase(active_.begin() + fi_now);
            if (fi_now < bookmark) bookmark--;
            active_.insert(active_.begin() + bookmark, {new_element, new_token});

            remove_from_stack(formatting_element);
            auto fb = std::find(open_.begin(), open_.end(), furthest_block);
            open_.insert(fb + 1, new_element);
        }
        return false;
    }

    // ---- The insertion modes ---------------------------------------------

    void initial(Token& t) {
        if (is_whitespace_char(t)) return;
        if (is_comment(t)) return insert_comment(t, Location{&doc_, nullptr});
        if (is_pi(t)) return insert_processing_instruction(t, Location{&doc_, nullptr});
        if (auto* d = std::get_if<Doctype>(&t)) {
            auto* doctype = doc_.create<dom::DocumentType>(d->name.value_or(U""), d->public_id.value_or(U""),
                                                           d->system_id.value_or(U""));
            doc_.append_child(doctype);
            doc_.set_mode(doctype_mode(*d));
            mode_ = Mode::BeforeHtml;
            return;
        }
        doc_.set_mode(dom::Document::Mode::Quirks);
        mode_ = Mode::BeforeHtml;
        reprocess(t);
    }

    void before_html(Token& t) {
        if (is_doctype(t)) return;
        if (is_comment(t)) return insert_comment(t, Location{&doc_, nullptr});
        if (is_pi(t)) return insert_processing_instruction(t, Location{&doc_, nullptr});
        if (is_whitespace_char(t)) return;
        if (start_is(t, {U"html"})) {
            Element* html = create_html_element(*as_start(t));
            insert_at({&doc_, nullptr}, html);
            open_.push_back(html);
            mode_ = Mode::BeforeHead;
            return;
        }
        if (as_end(t) && !end_is(t, {U"head", U"body", U"html", U"br"})) return;
        Element* html = create_element(U"html", Namespace::Html, {});
        insert_at({&doc_, nullptr}, html);
        open_.push_back(html);
        mode_ = Mode::BeforeHead;
        reprocess(t);
    }

    void before_head(Token& t) {
        if (is_whitespace_char(t)) return;
        if (is_comment(t)) return insert_comment(t);
        if (is_pi(t)) return insert_processing_instruction(t);
        if (is_doctype(t)) return;
        if (start_is(t, {U"html"})) return in_body(t);
        if (start_is(t, {U"head"})) {
            head_ = insert_html_element(*as_start(t));
            mode_ = Mode::InHead;
            return;
        }
        if (as_end(t) && !end_is(t, {U"head", U"body", U"html", U"br"})) return;
        head_ = insert_html_element(U"head");
        mode_ = Mode::InHead;
        reprocess(t);
    }

    void in_head(Token& t) {
        if (is_whitespace_char(t)) return insert_character(as_char(t)->c);
        if (is_comment(t)) return insert_comment(t);
        if (is_pi(t)) return insert_processing_instruction(t);
        if (is_doctype(t)) return;
        if (start_is(t, {U"html"})) return in_body(t);
        if (start_is(t, {U"base", U"basefont", U"bgsound", U"link", U"meta"})) {
            insert_html_element(*as_start(t));
            pop();
            return;
        }
        if (start_is(t, {U"title"})) return parse_text_only_element(*as_start(t), Tokeniser::State::Rcdata);
        // With scripting, noscript's contents are text.
        if (start_is(t, {U"noframes", U"style"}) || (scripting_ && start_is(t, {U"noscript"})))
            return parse_text_only_element(*as_start(t), Tokeniser::State::Rawtext);
        if (start_is(t, {U"noscript"})) {
            insert_html_element(*as_start(t));
            mode_ = Mode::InHeadNoscript;
            return;
        }
        if (start_is(t, {U"script"})) {
            insert_html_element(*as_start(t));
            tokeniser_.set_state(Tokeniser::State::ScriptData);
            original_mode_ = mode_;
            mode_ = Mode::Text;
            return;
        }
        if (end_is(t, {U"head"})) {
            pop();
            mode_ = Mode::AfterHead;
            return;
        }
        if (start_is(t, {U"template"})) {
            insert_marker();
            frameset_ok_ = false;
            mode_ = Mode::InTemplate;
            template_modes_.push_back(Mode::InTemplate);
            insert_html_element(*as_start(t));
            return;
        }
        if (end_is(t, {U"template"})) {
            if (!template_on_stack()) return;
            generate_all_implied_end_tags_thoroughly();
            pop_until(U"template");
            clear_active_formatting_to_last_marker();
            template_modes_.pop_back();
            reset_insertion_mode();
            return;
        }
        if (start_is(t, {U"head"}) || (as_end(t) && !end_is(t, {U"body", U"html", U"br"}))) return;
        pop();
        mode_ = Mode::AfterHead;
        reprocess(t);
    }

    void in_head_noscript(Token& t) {
        if (is_doctype(t)) return;
        if (start_is(t, {U"html"})) return in_body(t);
        if (end_is(t, {U"noscript"})) {
            pop();
            mode_ = Mode::InHead;
            return;
        }
        if (is_whitespace_char(t) || is_comment(t) || is_pi(t) ||
            start_is(t, {U"basefont", U"bgsound", U"link", U"meta", U"noframes", U"style"}))
            return in_head(t);
        if (start_is(t, {U"head", U"noscript"}) || (as_end(t) && !end_is(t, {U"br"}))) return;
        pop();
        mode_ = Mode::InHead;
        reprocess(t);
    }

    void after_head(Token& t) {
        if (is_whitespace_char(t)) return insert_character(as_char(t)->c);
        if (is_comment(t)) return insert_comment(t);
        if (is_pi(t)) return insert_processing_instruction(t);
        if (is_doctype(t)) return;
        if (start_is(t, {U"html"})) return in_body(t);
        if (start_is(t, {U"body"})) {
            insert_html_element(*as_start(t));
            frameset_ok_ = false;
            mode_ = Mode::InBody;
            return;
        }
        if (start_is(t, {U"frameset"})) {
            insert_html_element(*as_start(t));
            mode_ = Mode::InFrameset;
            return;
        }
        if (start_is(t, {U"base", U"basefont", U"bgsound", U"link", U"meta", U"noframes", U"script", U"style",
                         U"template", U"title"})) {
            open_.push_back(head_);
            in_head(t);
            remove_from_stack(head_);
            return;
        }
        if (end_is(t, {U"template"})) return in_head(t);
        if (start_is(t, {U"head"}) || (as_end(t) && !end_is(t, {U"body", U"html", U"br"}))) return;
        insert_html_element(U"body");
        frameset_ok_ = true;
        mode_ = Mode::InBody;
        reprocess(t);
    }

    void in_body(Token& t) {
        if (auto* c = as_char(t)) {
            if (c->c == 0) return;
            reconstruct_active_formatting_elements();
            insert_character(c->c);
            if (!is_whitespace(c->c)) frameset_ok_ = false;
            return;
        }
        if (is_comment(t)) return insert_comment(t);
        if (is_pi(t)) return insert_processing_instruction(t);
        if (is_doctype(t)) return;
        if (is_eof(t)) {
            if (!template_modes_.empty()) return in_template(t);
            stopped_ = true;
            return;
        }
        if (auto* s = as_start(t)) return in_body_start(t, *s);
        return in_body_end(t, *as_end(t));
    }

    void in_body_start(Token& t, const StartTag& s) {
        const std::u32string& n = s.name;
        if (n == U"html") {
            if (template_on_stack()) return;
            for (const auto& a : s.attributes)
                if (!open_[0]->has_attribute(a.name))
                    open_[0]->append_attribute({Namespace::None, U"", a.name, a.value});
            return;
        }
        if (one_of(n, {U"base", U"basefont", U"bgsound", U"link", U"meta", U"noframes", U"script", U"style",
                       U"template", U"title"}))
            return in_head(t);
        if (n == U"body") {
            if (open_.size() == 1 || !open_[1]->is_html(U"body") || template_on_stack()) return;
            frameset_ok_ = false;
            for (const auto& a : s.attributes)
                if (!open_[1]->has_attribute(a.name))
                    open_[1]->append_attribute({Namespace::None, U"", a.name, a.value});
            return;
        }
        if (n == U"frameset") {
            if (open_.size() == 1 || !open_[1]->is_html(U"body") || !frameset_ok_) return;
            if (open_[1]->parent()) open_[1]->parent()->remove_child(open_[1]);
            while (current() != open_[0]) pop();
            insert_html_element(s);
            mode_ = Mode::InFrameset;
            return;
        }
        if (one_of(n, {U"address", U"article", U"aside", U"blockquote", U"center", U"details", U"dialog", U"dir",
                       U"div", U"dl", U"fieldset", U"figcaption", U"figure", U"footer", U"header", U"hgroup",
                       U"main", U"menu", U"nav", U"ol", U"p", U"search", U"section", U"summary", U"ul"})) {
            if (has_in_scope(U"p", Scope::Button)) close_p();
            insert_html_element(s);
            return;
        }
        if (one_of(n, {U"h1", U"h2", U"h3", U"h4", U"h5", U"h6"})) {
            if (has_in_scope(U"p", Scope::Button)) close_p();
            if (current_is_html({U"h1", U"h2", U"h3", U"h4", U"h5", U"h6"})) pop();
            insert_html_element(s);
            return;
        }
        if (one_of(n, {U"pre", U"listing"})) {
            if (has_in_scope(U"p", Scope::Button)) close_p();
            insert_html_element(s);
            skip_next_newline_ = true;
            frameset_ok_ = false;
            return;
        }
        if (n == U"form") {
            if (form_ && !template_on_stack()) return;
            if (has_in_scope(U"p", Scope::Button)) close_p();
            Element* form = insert_html_element(s);
            if (!template_on_stack()) form_ = form;
            return;
        }
        if (n == U"li" || n == U"dd" || n == U"dt") {
            frameset_ok_ = false;
            for (int i = static_cast<int>(open_.size()) - 1; i >= 0; i--) {
                Element* node = open_[i];
                std::u32string_view closes;
                if (n == U"li" && node->is_html(U"li")) closes = U"li";
                if (n != U"li" && node->is_html(U"dd")) closes = U"dd";
                if (n != U"li" && node->is_html(U"dt")) closes = U"dt";
                if (!closes.empty()) {
                    generate_implied_end_tags(closes);
                    pop_until(closes);
                    break;
                }
                if (is_special(node) && !node->is_html(U"address") && !node->is_html(U"div") &&
                    !node->is_html(U"p"))
                    break;
            }
            if (has_in_scope(U"p", Scope::Button)) close_p();
            insert_html_element(s);
            return;
        }
        if (n == U"plaintext") {
            if (has_in_scope(U"p", Scope::Button)) close_p();
            insert_html_element(s);
            tokeniser_.set_state(Tokeniser::State::Plaintext);
            return;
        }
        if (n == U"button") {
            if (has_in_scope(U"button")) {
                generate_implied_end_tags();
                pop_until(U"button");
            }
            reconstruct_active_formatting_elements();
            insert_html_element(s);
            frameset_ok_ = false;
            return;
        }
        if (n == U"a") {
            for (int i = static_cast<int>(active_.size()) - 1; i >= 0 && active_[i].element; i--) {
                if (active_[i].element->is_html(U"a")) {
                    Element* existing = active_[i].element;
                    if (adoption_agency(s)) in_body_any_other_end_tag(s.name);
                    if (int j = formatting_index(existing); j >= 0) active_.erase(active_.begin() + j);
                    remove_from_stack(existing);
                    break;
                }
            }
            reconstruct_active_formatting_elements();
            push_formatting(insert_html_element(s), s);
            return;
        }
        if (one_of(n, {U"b", U"big", U"code", U"em", U"font", U"i", U"s", U"small", U"strike", U"strong", U"tt",
                       U"u"})) {
            reconstruct_active_formatting_elements();
            push_formatting(insert_html_element(s), s);
            return;
        }
        if (n == U"nobr") {
            reconstruct_active_formatting_elements();
            if (has_in_scope(U"nobr")) {
                if (adoption_agency(s)) in_body_any_other_end_tag(s.name);
                reconstruct_active_formatting_elements();
            }
            push_formatting(insert_html_element(s), s);
            return;
        }
        if (one_of(n, {U"applet", U"marquee", U"object"})) {
            reconstruct_active_formatting_elements();
            insert_html_element(s);
            insert_marker();
            frameset_ok_ = false;
            return;
        }
        if (n == U"table") {
            if (doc_.mode() != dom::Document::Mode::Quirks && has_in_scope(U"p", Scope::Button)) close_p();
            insert_html_element(s);
            frameset_ok_ = false;
            mode_ = Mode::InTable;
            return;
        }
        if (one_of(n, {U"area", U"br", U"embed", U"img", U"keygen", U"wbr"})) {
            reconstruct_active_formatting_elements();
            insert_html_element(s);
            pop();
            frameset_ok_ = false;
            return;
        }
        if (n == U"input") {
            if (has_in_scope(U"select")) pop_until(U"select");
            reconstruct_active_formatting_elements();
            insert_html_element(s);
            pop();
            auto type = token_attribute(s, U"type");
            if (!type || !ascii_iequals(*type, U"hidden")) frameset_ok_ = false;
            return;
        }
        if (one_of(n, {U"param", U"source", U"track"})) {
            insert_html_element(s);
            pop();
            return;
        }
        if (n == U"hr") {
            if (has_in_scope(U"p", Scope::Button)) close_p();
            if (has_in_scope(U"select")) generate_implied_end_tags();
            insert_html_element(s);
            pop();
            frameset_ok_ = false;
            return;
        }
        if (n == U"image") {
            std::get<StartTag>(t).name = U"img";
            return reprocess(t);
        }
        if (n == U"textarea") {
            insert_html_element(s);
            skip_next_newline_ = true;
            tokeniser_.set_state(Tokeniser::State::Rcdata);
            original_mode_ = mode_;
            frameset_ok_ = false;
            mode_ = Mode::Text;
            return;
        }
        if (n == U"xmp") {
            if (has_in_scope(U"p", Scope::Button)) close_p();
            reconstruct_active_formatting_elements();
            frameset_ok_ = false;
            return parse_text_only_element(s, Tokeniser::State::Rawtext);
        }
        if (n == U"iframe") {
            frameset_ok_ = false;
            return parse_text_only_element(s, Tokeniser::State::Rawtext);
        }
        if (n == U"noembed" || (n == U"noscript" && scripting_)) return parse_text_only_element(s, Tokeniser::State::Rawtext);
        if (n == U"select") {
            if (has_in_scope(U"select")) {
                pop_until(U"select");
                return;
            }
            reconstruct_active_formatting_elements();
            insert_html_element(s);
            frameset_ok_ = false;
            return;
        }
        if (n == U"option") {
            if (has_in_scope(U"select"))
                generate_implied_end_tags(U"optgroup");
            else if (current()->is_html(U"option"))
                pop();
            reconstruct_active_formatting_elements();
            insert_html_element(s);
            return;
        }
        if (n == U"optgroup") {
            if (has_in_scope(U"select"))
                generate_implied_end_tags();
            else if (current()->is_html(U"option"))
                pop();
            reconstruct_active_formatting_elements();
            insert_html_element(s);
            return;
        }
        if (n == U"rb" || n == U"rtc") {
            if (has_in_scope(U"ruby")) generate_implied_end_tags();
            insert_html_element(s);
            return;
        }
        if (n == U"rp" || n == U"rt") {
            if (has_in_scope(U"ruby")) generate_implied_end_tags(U"rtc");
            insert_html_element(s);
            return;
        }
        if (n == U"math" || n == U"svg") {
            reconstruct_active_formatting_elements();
            insert_foreign_element(s, n == U"math" ? Namespace::MathMl : Namespace::Svg);
            if (s.self_closing) pop();
            return;
        }
        if (one_of(n, {U"caption", U"col", U"colgroup", U"frame", U"head", U"tbody", U"td", U"tfoot", U"th",
                       U"thead", U"tr"}))
            return;
        reconstruct_active_formatting_elements();
        insert_html_element(s);
    }

    void in_body_end(Token& t, const EndTag& e) {
        const std::u32string& n = e.name;
        if (n == U"template") return in_head(t);
        if (n == U"body" || n == U"html") {
            if (!has_in_scope(U"body")) return;
            mode_ = Mode::AfterBody;
            if (n == U"html") reprocess(t);
            return;
        }
        if (one_of(n, {U"address", U"article", U"aside", U"blockquote", U"button", U"center", U"details",
                       U"dialog", U"dir", U"div", U"dl", U"fieldset", U"figcaption", U"figure", U"footer",
                       U"header", U"hgroup", U"listing", U"main", U"menu", U"nav", U"ol", U"pre", U"search",
                       U"section", U"select", U"summary", U"ul"})) {
            if (!has_in_scope(n)) return;
            generate_implied_end_tags();
            pop_until(n);
            return;
        }
        if (n == U"form") {
            if (!template_on_stack()) {
                Element* node = form_;
                form_ = nullptr;
                if (!node || !has_element_in_scope(node)) return;
                generate_implied_end_tags();
                remove_from_stack(node);
            } else {
                if (!has_in_scope(U"form")) return;
                generate_implied_end_tags();
                pop_until(U"form");
            }
            return;
        }
        if (n == U"p") {
            if (!has_in_scope(U"p", Scope::Button)) insert_html_element(U"p");
            close_p();
            return;
        }
        if (n == U"li") {
            if (!has_in_scope(U"li", Scope::ListItem)) return;
            generate_implied_end_tags(U"li");
            pop_until(U"li");
            return;
        }
        if (n == U"dd" || n == U"dt") {
            if (!has_in_scope(n)) return;
            generate_implied_end_tags(n);
            pop_until(n);
            return;
        }
        if (one_of(n, {U"h1", U"h2", U"h3", U"h4", U"h5", U"h6"})) {
            Names headings = {U"h1", U"h2", U"h3", U"h4", U"h5", U"h6"};
            if (!has_in_scope(headings)) return;
            generate_implied_end_tags();
            pop_until(headings);
            return;
        }
        if (one_of(n, {U"a", U"b", U"big", U"code", U"em", U"font", U"i", U"nobr", U"s", U"small", U"strike",
                       U"strong", U"tt", U"u"})) {
            if (adoption_agency(e)) in_body_any_other_end_tag(n);
            return;
        }
        if (one_of(n, {U"applet", U"marquee", U"object"})) {
            if (!has_in_scope(n)) return;
            generate_implied_end_tags();
            pop_until(n);
            clear_active_formatting_to_last_marker();
            return;
        }
        if (n == U"br") {
            // As a <br> start tag with no attributes.
            reconstruct_active_formatting_elements();
            insert_html_element(U"br");
            pop();
            frameset_ok_ = false;
            return;
        }
        in_body_any_other_end_tag(n);
    }

    void in_body_any_other_end_tag(const std::u32string& name) {
        for (int i = static_cast<int>(open_.size()) - 1; i >= 0; i--) {
            Element* node = open_[i];
            if (node->is_html(name)) {
                generate_implied_end_tags(name);
                pop_until(node);
                return;
            }
            if (is_special(node)) return;
        }
    }

    void text(Token& t) {
        if (auto* c = as_char(t)) return insert_character(c->c);
        if (is_eof(t)) {
            pop();
            mode_ = original_mode_;
            return reprocess(t);
        }
        // A script's end tag: the script runs here, if there are hooks.
        Element* element = current();
        pop();
        mode_ = original_mode_;
        if (hooks_ && element->is_html(U"script") && end_is(t, {U"script"})) hooks_->script_end_tag(*element);
    }

    void in_table(Token& t) {
        if (as_char(t) && current_is_html({U"table", U"tbody", U"template", U"tfoot", U"thead", U"tr"})) {
            pending_table_characters_.clear();
            original_mode_ = mode_;
            mode_ = Mode::InTableText;
            return reprocess(t);
        }
        if (is_comment(t)) return insert_comment(t);
        if (is_pi(t)) return insert_processing_instruction(t);
        if (is_doctype(t)) return;
        if (start_is(t, {U"caption"})) {
            clear_stack_back_to({U"table", U"template", U"html"});
            insert_marker();
            insert_html_element(*as_start(t));
            mode_ = Mode::InCaption;
            return;
        }
        if (start_is(t, {U"colgroup"})) {
            clear_stack_back_to({U"table", U"template", U"html"});
            insert_html_element(*as_start(t));
            mode_ = Mode::InColumnGroup;
            return;
        }
        if (start_is(t, {U"col"})) {
            clear_stack_back_to({U"table", U"template", U"html"});
            insert_html_element(U"colgroup");
            mode_ = Mode::InColumnGroup;
            return reprocess(t);
        }
        if (start_is(t, {U"tbody", U"tfoot", U"thead"})) {
            clear_stack_back_to({U"table", U"template", U"html"});
            insert_html_element(*as_start(t));
            mode_ = Mode::InTableBody;
            return;
        }
        if (start_is(t, {U"td", U"th", U"tr"})) {
            clear_stack_back_to({U"table", U"template", U"html"});
            insert_html_element(U"tbody");
            mode_ = Mode::InTableBody;
            return reprocess(t);
        }
        if (start_is(t, {U"table"})) {
            if (!has_in_scope(U"table", Scope::Table)) return;
            pop_until(U"table");
            reset_insertion_mode();
            return reprocess(t);
        }
        if (end_is(t, {U"table"})) {
            if (!has_in_scope(U"table", Scope::Table)) return;
            pop_until(U"table");
            reset_insertion_mode();
            return;
        }
        if (end_is(t, {U"body", U"caption", U"col", U"colgroup", U"html", U"tbody", U"td", U"tfoot", U"th",
                       U"thead", U"tr"}))
            return;
        if (start_is(t, {U"style", U"script", U"template"}) || end_is(t, {U"template"})) return in_head(t);
        if (start_is(t, {U"input"})) {
            auto type = token_attribute(*as_start(t), U"type");
            if (type && ascii_iequals(*type, U"hidden")) {
                insert_html_element(*as_start(t));
                pop();
                return;
            }
        }
        if (start_is(t, {U"form"})) {
            if (form_ && !template_on_stack()) return;
            Element* form = insert_html_element(*as_start(t));
            if (!template_on_stack()) form_ = form;
            pop();
            return;
        }
        if (is_eof(t)) return in_body(t);
        in_table_anything_else(t);
    }

    void in_table_anything_else(Token& t) {
        foster_parenting_ = true;
        in_body(t);
        foster_parenting_ = false;
    }

    void in_table_text(Token& t) {
        if (auto* c = as_char(t)) {
            if (c->c != 0) pending_table_characters_.push_back(c->c);
            return;
        }
        bool all_whitespace = std::all_of(pending_table_characters_.begin(), pending_table_characters_.end(),
                                          [](char32_t c) { return is_whitespace(c); });
        for (char32_t c : pending_table_characters_) {
            if (all_whitespace) {
                insert_character(c);
            } else {
                Token character = Character{c};
                in_table_anything_else(character);
            }
        }
        pending_table_characters_.clear();
        mode_ = original_mode_;
        reprocess(t);
    }

    void in_caption(Token& t) {
        bool closes = end_is(t, {U"caption"});
        bool closes_and_reprocesses =
            start_is(t, {U"caption", U"col", U"colgroup", U"tbody", U"td", U"tfoot", U"th", U"thead", U"tr"}) ||
            end_is(t, {U"table"});
        if (closes || closes_and_reprocesses) {
            if (!has_in_scope(U"caption", Scope::Table)) return;
            generate_implied_end_tags();
            pop_until(U"caption");
            clear_active_formatting_to_last_marker();
            mode_ = Mode::InTable;
            if (closes_and_reprocesses) reprocess(t);
            return;
        }
        if (end_is(t, {U"body", U"col", U"colgroup", U"html", U"tbody", U"td", U"tfoot", U"th", U"thead", U"tr"}))
            return;
        in_body(t);
    }

    void in_column_group(Token& t) {
        if (is_whitespace_char(t)) return insert_character(as_char(t)->c);
        if (is_comment(t)) return insert_comment(t);
        if (is_pi(t)) return insert_processing_instruction(t);
        if (is_doctype(t)) return;
        if (start_is(t, {U"html"})) return in_body(t);
        if (start_is(t, {U"col"})) {
            insert_html_element(*as_start(t));
            pop();
            return;
        }
        if (end_is(t, {U"colgroup"})) {
            if (!current()->is_html(U"colgroup")) return;
            pop();
            mode_ = Mode::InTable;
            return;
        }
        if (end_is(t, {U"col"})) return;
        if (start_is(t, {U"template"}) || end_is(t, {U"template"})) return in_head(t);
        if (is_eof(t)) return in_body(t);
        if (!current()->is_html(U"colgroup")) return;
        pop();
        mode_ = Mode::InTable;
        reprocess(t);
    }

    void in_table_body(Token& t) {
        Names body_context = {U"tbody", U"tfoot", U"thead", U"template", U"html"};
        if (start_is(t, {U"tr"})) {
            clear_stack_back_to(body_context);
            insert_html_element(*as_start(t));
            mode_ = Mode::InRow;
            return;
        }
        if (start_is(t, {U"th", U"td"})) {
            clear_stack_back_to(body_context);
            insert_html_element(U"tr");
            mode_ = Mode::InRow;
            return reprocess(t);
        }
        if (end_is(t, {U"tbody", U"tfoot", U"thead"})) {
            if (!has_in_scope(as_end(t)->name, Scope::Table)) return;
            clear_stack_back_to(body_context);
            pop();
            mode_ = Mode::InTable;
            return;
        }
        if (start_is(t, {U"caption", U"col", U"colgroup", U"tbody", U"tfoot", U"thead"}) || end_is(t, {U"table"})) {
            if (!has_in_scope({U"tbody", U"thead", U"tfoot"}, Scope::Table)) return;
            clear_stack_back_to(body_context);
            pop();
            mode_ = Mode::InTable;
            return reprocess(t);
        }
        if (end_is(t, {U"body", U"caption", U"col", U"colgroup", U"html", U"td", U"th", U"tr"})) return;
        in_table(t);
    }

    void in_row(Token& t) {
        Names row_context = {U"tr", U"template", U"html"};
        if (start_is(t, {U"th", U"td"})) {
            clear_stack_back_to(row_context);
            insert_html_element(*as_start(t));
            mode_ = Mode::InCell;
            insert_marker();
            return;
        }
        if (end_is(t, {U"tr"})) {
            if (!has_in_scope(U"tr", Scope::Table)) return;
            clear_stack_back_to(row_context);
            pop();
            mode_ = Mode::InTableBody;
            return;
        }
        if (start_is(t, {U"caption", U"col", U"colgroup", U"tbody", U"tfoot", U"thead", U"tr"}) ||
            end_is(t, {U"table"})) {
            if (!has_in_scope(U"tr", Scope::Table)) return;
            clear_stack_back_to(row_context);
            pop();
            mode_ = Mode::InTableBody;
            return reprocess(t);
        }
        if (end_is(t, {U"tbody", U"tfoot", U"thead"})) {
            if (!has_in_scope(as_end(t)->name, Scope::Table)) return;
            if (!has_in_scope(U"tr", Scope::Table)) return;
            clear_stack_back_to(row_context);
            pop();
            mode_ = Mode::InTableBody;
            return reprocess(t);
        }
        if (end_is(t, {U"body", U"caption", U"col", U"colgroup", U"html", U"td", U"th"})) return;
        in_table(t);
    }

    void close_the_cell() {
        generate_implied_end_tags();
        pop_until({U"td", U"th"});
        clear_active_formatting_to_last_marker();
        mode_ = Mode::InRow;
    }

    void in_cell(Token& t) {
        if (end_is(t, {U"td", U"th"})) {
            const std::u32string& n = as_end(t)->name;
            if (!has_in_scope(n, Scope::Table)) return;
            generate_implied_end_tags();
            pop_until(n);
            clear_active_formatting_to_last_marker();
            mode_ = Mode::InRow;
            return;
        }
        if (start_is(t, {U"caption", U"col", U"colgroup", U"tbody", U"td", U"tfoot", U"th", U"thead", U"tr"})) {
            close_the_cell();
            return reprocess(t);
        }
        if (end_is(t, {U"body", U"caption", U"col", U"colgroup", U"html"})) return;
        if (end_is(t, {U"table", U"tbody", U"tfoot", U"thead", U"tr"})) {
            if (!has_in_scope(as_end(t)->name, Scope::Table)) return;
            close_the_cell();
            return reprocess(t);
        }
        in_body(t);
    }

    void switch_template_mode(Mode mode, Token& t) {
        template_modes_.pop_back();
        template_modes_.push_back(mode);
        mode_ = mode;
        reprocess(t);
    }

    void in_template(Token& t) {
        if (as_char(t) || is_comment(t) || is_pi(t) || is_doctype(t)) return in_body(t);
        if (start_is(t, {U"base", U"basefont", U"bgsound", U"link", U"meta", U"noframes", U"script", U"style",
                         U"template", U"title"}) ||
            end_is(t, {U"template"}))
            return in_head(t);
        if (start_is(t, {U"caption", U"colgroup", U"tbody", U"tfoot", U"thead"}))
            return switch_template_mode(Mode::InTable, t);
        if (start_is(t, {U"col"})) return switch_template_mode(Mode::InColumnGroup, t);
        if (start_is(t, {U"tr"})) return switch_template_mode(Mode::InTableBody, t);
        if (start_is(t, {U"td", U"th"})) return switch_template_mode(Mode::InRow, t);
        if (as_start(t)) return switch_template_mode(Mode::InBody, t);
        if (as_end(t)) return;
        // End of file.
        if (!template_on_stack()) {
            stopped_ = true;
            return;
        }
        pop_until(U"template");
        clear_active_formatting_to_last_marker();
        template_modes_.pop_back();
        reset_insertion_mode();
        reprocess(t);
    }

    void after_body(Token& t) {
        if (is_whitespace_char(t)) return in_body(t);
        if (is_comment(t)) return insert_comment(t, Location{open_[0], nullptr});
        if (is_pi(t)) return insert_processing_instruction(t, Location{open_[0], nullptr});
        if (is_doctype(t)) return;
        if (start_is(t, {U"html"})) return in_body(t);
        if (end_is(t, {U"html"})) {
            mode_ = Mode::AfterAfterBody;
            return;
        }
        if (is_eof(t)) {
            stopped_ = true;
            return;
        }
        mode_ = Mode::InBody;
        reprocess(t);
    }

    void in_frameset(Token& t) {
        if (is_whitespace_char(t)) return insert_character(as_char(t)->c);
        if (is_comment(t)) return insert_comment(t);
        if (is_pi(t)) return insert_processing_instruction(t);
        if (is_doctype(t)) return;
        if (start_is(t, {U"html"})) return in_body(t);
        if (start_is(t, {U"frameset"})) {
            insert_html_element(*as_start(t));
            return;
        }
        if (end_is(t, {U"frameset"})) {
            if (current() == open_[0]) return;
            pop();
            if (!current()->is_html(U"frameset")) mode_ = Mode::AfterFrameset;
            return;
        }
        if (start_is(t, {U"frame"})) {
            insert_html_element(*as_start(t));
            pop();
            return;
        }
        if (start_is(t, {U"noframes"})) return in_head(t);
        if (is_eof(t)) stopped_ = true;
    }

    void after_frameset(Token& t) {
        if (is_whitespace_char(t)) return insert_character(as_char(t)->c);
        if (is_comment(t)) return insert_comment(t);
        if (is_pi(t)) return insert_processing_instruction(t);
        if (is_doctype(t)) return;
        if (start_is(t, {U"html"})) return in_body(t);
        if (end_is(t, {U"html"})) {
            mode_ = Mode::AfterAfterFrameset;
            return;
        }
        if (start_is(t, {U"noframes"})) return in_head(t);
        if (is_eof(t)) stopped_ = true;
    }

    void after_after_body(Token& t) {
        if (is_comment(t)) return insert_comment(t, Location{&doc_, nullptr});
        if (is_pi(t)) return insert_processing_instruction(t, Location{&doc_, nullptr});
        if (is_doctype(t) || is_whitespace_char(t) || start_is(t, {U"html"})) return in_body(t);
        if (is_eof(t)) {
            stopped_ = true;
            return;
        }
        mode_ = Mode::InBody;
        reprocess(t);
    }

    void after_after_frameset(Token& t) {
        if (is_comment(t)) return insert_comment(t, Location{&doc_, nullptr});
        if (is_pi(t)) return insert_processing_instruction(t, Location{&doc_, nullptr});
        if (is_doctype(t) || is_whitespace_char(t) || start_is(t, {U"html"})) return in_body(t);
        if (is_eof(t)) {
            stopped_ = true;
            return;
        }
        if (start_is(t, {U"noframes"})) return in_head(t);
    }

    // ---- Foreign content --------------------------------------------------

    void in_foreign_content(Token& t) {
        if (auto* c = as_char(t)) {
            insert_character(c->c == 0 ? 0xFFFD : c->c);
            if (!is_whitespace(c->c) && c->c != 0) frameset_ok_ = false;
            return;
        }
        if (is_comment(t)) return insert_comment(t);
        if (is_pi(t)) return insert_processing_instruction(t);
        if (is_doctype(t)) return;

        auto* s = as_start(t);
        bool breaks_out =
            (s && one_of(s->name, {U"b", U"big", U"blockquote", U"body", U"br", U"center", U"code", U"dd", U"div",
                                   U"dl", U"dt", U"em", U"embed", U"h1", U"h2", U"h3", U"h4", U"h5", U"h6",
                                   U"head", U"hr", U"i", U"img", U"li", U"listing", U"menu", U"meta", U"nobr",
                                   U"ol", U"p", U"pre", U"ruby", U"s", U"small", U"span", U"strong", U"strike",
                                   U"sub", U"sup", U"table", U"tt", U"u", U"ul", U"var"})) ||
            (s && s->name == U"font" &&
             (token_attribute(*s, U"color") || token_attribute(*s, U"face") || token_attribute(*s, U"size"))) ||
            end_is(t, {U"br", U"p"});
        if (breaks_out) {
            while (!is_mathml_text_integration_point(current()) && !is_html_integration_point(current()) &&
                   current()->ns() != Namespace::Html)
                pop();
            return process(mode_, t);
        }

        if (s) {
            Namespace ns = current()->ns();
            StartTag tag = *s;
            if (ns == Namespace::Svg) {
                for (auto [from, to] : kSvgTagNames)
                    if (tag.name == from) tag.name = to;
            }
            insert_foreign_element(tag, ns);
            // A self-closing SVG script would run here; scripts don't.
            if (s->self_closing) pop();
            return;
        }

        auto* e = as_end(t);
        if (e->name == U"script" && current()->ns() == Namespace::Svg && current()->local_name() == U"script") {
            pop();
            return;
        }
        auto lowered = [](std::u32string s) {
            for (char32_t& c : s) c = ascii_lower(c);
            return s;
        };
        for (int i = static_cast<int>(open_.size()) - 1; i > 0; i--) {
            Element* node = open_[i];
            if (lowered(node->local_name()) == e->name) {
                pop_until(node);
                return;
            }
            if (open_[i - 1]->ns() == Namespace::Html) return process(mode_, t);
        }
    }

    dom::Document& doc_;
    Tokeniser& tokeniser_;
    ParseHooks* hooks_ = nullptr;
    bool scripting_ = false;
    Element* context_ = nullptr;
    Mode mode_ = Mode::Initial;
    Mode original_mode_ = Mode::Initial;
    std::vector<Mode> template_modes_;
    std::vector<Element*> open_;
    std::vector<Formatting> active_;
    Element* head_ = nullptr;
    Element* form_ = nullptr;
    bool frameset_ok_ = true;
    bool foster_parenting_ = false;
    bool skip_next_newline_ = false;
    bool stopped_ = false;
    std::vector<char32_t> pending_table_characters_;
};

}  // namespace

std::unique_ptr<dom::Document> parse(std::u32string input, net::Url url, ParseHooks* hooks) {
    auto document = std::make_unique<dom::Document>(std::move(url));
    if (hooks) hooks->document_created(*document);
    Tokeniser tokeniser(std::move(input));
    TreeBuilder(*document, tokeniser, hooks).run();
    return document;
}

std::vector<dom::Node*> parse_fragment(dom::Element& context, std::u32string input) {
    // A document of its own, in the context's quirks mode; the nodes are
    // then moved to the context's document's arena by adopting them.
    dom::Document& owner = context.document();
    Tokeniser tokeniser(std::move(input));
    const auto& n = context.local_name();
    if (context.ns() == Namespace::Html) {
        if (n == U"title" || n == U"textarea") tokeniser.set_state(Tokeniser::State::Rcdata);
        else if (n == U"style" || n == U"xmp" || n == U"iframe" || n == U"noembed" || n == U"noframes" || n == U"noscript")
            tokeniser.set_state(Tokeniser::State::Rawtext);
        else if (n == U"script") tokeniser.set_state(Tokeniser::State::ScriptData);
        else if (n == U"plaintext") tokeniser.set_state(Tokeniser::State::Plaintext);
    }
    // The nodes are made in the context's own document, under a root
    // that isn't in its tree.
    Element* root = forms::create_element(owner, Namespace::Html, U"html");
    TreeBuilder builder(owner, tokeniser);
    builder.start_fragment(&context, root);
    builder.run();
    std::vector<dom::Node*> out(root->children().begin(), root->children().end());
    for (dom::Node* child : out) root->remove_child(child);
    return out;
}

}  // namespace html
