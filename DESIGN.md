# How tinybrowser works

A web browser in C++, for learning how real ones such as Chrome work,
as tinyproxy is for nginx. Understanding comes first. It's built to
the web's specs, cut down to a subset, and where a spec leaves a choice
to the browser, it does what Chromium does. But it isn't a copy: where
a name in Chromium would make it harder to follow, it uses a clearer
one and gives Chromium's alongside. It uses ideas from Chromium and V8,
never their code.

It's C++20 and its standard library, plus macOS's own APIs to draw:
Cocoa for the window and input, CoreGraphics for shapes, and CoreText
to measure and draw text. Only `platform/`, in Objective-C++ (`.mm`),
touches them; everything else is plain C++. So it runs only on macOS.
It's built with `make`, as `../tinysql/` and `../tinyproxy/` are.

It has two halves, kept apart as Chrome keeps them:

- **The engine** runs JavaScript, as V8 does: it parses scripts and
  runs them, and knows nothing of pages, the DOM or the network.
- **The browser** is everything else, as Blink and the rest of Chrome
  are: fetching, parsing HTML and CSS, layout, drawing, and the
  objects scripts are given, such as `document`, `fetch` and
  `localStorage`. It's the engine's host: the runtime around it.

Each stage's details are written here, after reading the specs it
follows, before that stage is built. The stages are under "Stages" and
in `TODO.md`.

## The specs

| Part | Spec |
|---|---|
| URLs, `URLSearchParams` | WHATWG URL |
| HTTP | RFC 9112 (HTTP/1.1) and RFC 9110 (HTTP semantics) |
| Bytes to text | WHATWG Encoding |
| Parsing HTML, the DOM it builds | WHATWG HTML, "Parsing HTML documents"; WHATWG DOM |
| Styles and layout | CSS 2.1; CSS Cascade 4; CSS Custom Properties 1; CSS Flexible Box Layout 1; CSS Grid Layout 1; CSS Tables 3 |
| JavaScript, with modules and regular expressions | ECMAScript (ECMA-262) |
| The DOM's objects in JavaScript | Web IDL |
| The event loop, scripts, `localStorage`, `location`, `history`, `atob` | WHATWG HTML |
| Forms, focus and submitting | WHATWG HTML, "Forms" and "User interaction"; WHATWG URL's `application/x-www-form-urlencoded`; RFC 7578 (`multipart/form-data`); Selectors 4's `:focus-visible` |
| Fetching, origins and CORS | WHATWG Fetch; WHATWG HTML, "Origin" |
| `crypto.randomUUID()` | Web Crypto |

## Terms

- **Document:** one page, the tree of nodes that parsing HTML builds
  (the DOM).
- **Origin:** a page's scheme, host and port. `http://localhost:8080`
  and `http://localhost:8000` are different origins, as their ports
  differ.
- **Engine:** the JavaScript engine, as above (V8's job).
- **Host:** what the engine runs in, the browser, which gives scripts
  everything that isn't the language itself (ECMAScript calls it the
  host, and leaves to it such things as when promise jobs run).

## Showing a page

A page goes through these steps, as Chromium's do, each one's output
the next one's input:

```
URL ─► fetch ─► tokenise ─► build the tree ─► style ─► layout ─► paint ─► draw
                (HTML spec's two parsing stages)  computed   fragment   display
                          DOM                     styles     tree       list
```

- **Fetch:** the bytes of the page, over HTTP.
- **Tokenise and build the tree:** the HTML spec's two parsing stages.
  The tokeniser is a state machine that turns characters into tokens
  (DOCTYPE, start tag, end tag, comment, character, end of file), and
  tree construction turns tokens into the document, by insertion mode
  (such as "in head" and "in body"), with the stack of open elements.
- **Style:** each element's computed style, from the cascade:
  origin and importance, then specificity, then order. Values go
  through CSS 2.1's stages: specified, computed, used, actual.
- **Layout:** each box's size and position, as CSS 2.1's visual
  formatting model says: block boxes stacked down the page, inline
  boxes across it in line boxes. Its output is the fragment tree,
  Chromium's name for it.
- **Paint:** what to draw, in order, as a list of drawing commands:
  the display list, Chromium's name for it.
- **Draw:** the display list drawn into the window by `platform/`.

## Scripts

The engine runs scripts; the browser decides when, with the HTML
spec's event loop:

- Run the oldest task from a task queue (a click, a timer, a reply
  arriving), then run every microtask (promise callbacks), then, when
  it's time to show a new frame, update the rendering: style, layout
  and paint again.
- Promises are the engine's, but when their callbacks run is the
  host's: ECMAScript asks the host to schedule each promise job, and
  HTML puts it on the microtask queue.
- The DOM's objects reach scripts through bindings, as Blink's do from
  the specs' Web IDL: each DOM class in C++ gets a JavaScript object
  that wraps it.

## The network

tinybrowser has its own HTTP/1.1 client, on sockets, as Chrome has its
own network stack. There's no TLS, as across tinyAmazon, so only
`http://` URLs load.

What a page may do across origins follows WHATWG Fetch:

- A page may read a reply from another origin only if the reply allows
  it, with `Access-Control-Allow-Origin` set to `*` or to the page's
  origin (CORS).
- A request that isn't a CORS-safelisted one, such as a `POST` with
  `Content-Type: application/json` or any request with an
  `Authorization` header, first sends an `OPTIONS` preflight, with
  `Access-Control-Request-Method` and `-Headers`, and goes ahead only
  if the reply allows them.
- `localStorage` is kept per origin.

## Processes

At first, one process does it all. From stage 10 it's split as Chrome
is:

- **The browser process:** the window, input, history, the network,
  storage and the clipboard: it fetches each page it navigates to.
- **The renderer process:** parsing, style, layout, paint and the
  engine, for the page, with no network or window of its own; it asks
  the browser process for both.

## Stages

Each one is designed here in full before it's built.

1. **Fetch and show text:** URLs, the HTTP client, decoding, the HTML
   tokeniser, and the page's text printed. Designed in full below.
2. **The DOM, layout and drawing:** tree construction, block and
   inline layout with line wrapping, painting into a window,
   scrolling, and following links. Designed in full below.
3. **CSS:** parsing style sheets, selectors, the cascade, inheritance,
   custom properties, the box model, colours and fonts, and flexbox.
   Designed in full below.
4. **Grid:** CSS grid layout. Designed in full below.
5. **Tables:** table layout. Designed in full below.
6. **Forms:** inputs and buttons, focus, typing, and submitting.
   Designed in full below.
7. **JavaScript:** the engine, first as a tree-walking interpreter that
   runs the parsed program directly, with closures, objects,
   prototypes, classes, arrow functions, template strings, promises,
   `async`/`await`, modules, and regular expressions on a backtracking
   matcher, as V8's Irregexp is one; then the DOM bindings, the event
   loop, and the browser's objects the shop's pages use, such as
   `location`, `history`, `URLSearchParams` and `atob`. Designed in
   full below.
8. **Origins:** same-origin rules, CORS with preflights, and
   `localStorage`. Designed in full below.
9. **Bytecode:** the engine compiles each function to bytecode and
   runs that, as V8's Ignition does: a register machine with an
   accumulator. Designed in full below.
10. **Processes:** the browser process and the renderer process, as
   above, a renderer per site, in a sandbox. Designed in full below.
11. **The URL box:** a toolbar with the page's URL, to type one into.
   Designed in full below.

## Stage 1: fetch and show text

### Running it

```
make -C tinybrowser
tinybrowser/tinybrowser http://localhost:8080/
```

It takes one URL, prints the page's text to standard output, and
exits. (Stage 2 shows the page in a window instead.) A URL that
doesn't parse, one that isn't `http:`, or a network
error is reported on standard error, with exit status 1. A reply such
as a `404` is still a page, and its text is printed, as a browser
shows a server's error page.

### URLs

`net/url.cpp` is the URL spec's basic URL parser, a state machine over
code points, and its serialiser. A URL is a scheme, a username and
password, a host (or none), a port (none when it's the scheme's
default, such as 80 for `http`), a path (a list of segments, or one
opaque string for URLs such as `mailto:x`), a query and a fragment.
It parses relative URLs against a base, which stage 2's links need.

Hosts are parsed as the spec says: an IPv6 address in brackets, an
IPv4 address (with its old forms, such as `0x7f.1`), or a domain,
which is percent-decoded, lowercased, and refused if it holds a
forbidden code point; a URL whose scheme isn't special (`http`,
`https`, `ws`, `wss`, `ftp`, `file`) gets an opaque host instead.

What's left out:

- Non-ASCII domains fail to parse. The spec turns them into ASCII with
  Unicode's IDNA processing (UTS 46), large tables of its own.
- `file:` URLs fail to parse, as nothing here reads files; their
  states are mostly Windows drive-letter rules.
- The parser's "state override", which only the setters on `location`
  and `URL` objects use. Stage 7 adds it if they need it.
- Validation errors aren't reported; they're the spec's notes for
  authors, not failures.

### Fetching a page

`net/http.cpp` sends a `GET` over a socket, as RFC 9112 says, and
follows redirects as Fetch does.

- The host is looked up with `getaddrinfo`, and each address tried in
  turn until one connects.
- The request is `GET <path>?<query> HTTP/1.1`, never with the
  fragment, and these headers:
  - `Host`, the host and the port if it isn't the default.
  - `Accept: text/html,application/xhtml+xml,application/xml;q=0.9,*/*;q=0.8`,
    Fetch's value for a document.
  - `User-Agent: tinybrowser/0.1`. Fetch encourages browsers to start
    it with `Mozilla/5.0 (` for old sites' sake; there are none here.
  - `Connection: close`: one request per connection until keep-alive.
- The reply is read as RFC 9112 says:
  - Lines end in CRLF, or a bare LF, which it allows a recipient to
    accept. A header line that starts with a space or tab continues
    the one before (obsolete line folding), joined with a space.
  - A `1xx` reply other than `101` is skipped, and the next one read.
    `101` is an error, as nothing asked to switch protocols.
  - Where the body ends, in RFC 9112's order: none for `204` and
    `304`; chunked if `Transfer-Encoding`'s last coding is `chunked`,
    and until the connection closes if it's anything else; then
    `Content-Length`, which may be a list of the same number but is
    otherwise an error if it's not a number; and until the connection
    closes if there's neither.
  - A chunked body's chunk extensions and trailer fields are read and
    dropped.
  - A body cut short by the connection closing is an error.
- Redirects follow Fetch's "HTTP-redirect fetch": a `301`, `302`,
  `303`, `307` or `308` with a `Location` is followed, that URL parsed
  against the reply's own. It's an error if it doesn't parse, if it
  isn't `http:` or `https:` (and `https:` then fails, as there's no
  TLS), or if it's the 21st redirect. A `Location` with no fragment
  keeps the request's. A redirect with no `Location` is the page.
- No timeouts yet: a server that never answers hangs it.

### Decoding

The page's bytes become text as the Encoding spec decodes UTF-8, and
nothing else:

- A `charset` on the reply's `Content-Type` must be one of UTF-8's
  labels (`utf-8`, `utf8`, `unicode-1-1-utf-8`, `unicode11utf8`,
  `unicode20utf8`, `x-unicode20utf8`, any case, trimmed); any other is
  refused.
- A UTF-8 byte order mark is dropped; a UTF-16 one (`FE FF` or
  `FF FE`) is refused.
- Bytes that aren't valid UTF-8 become U+FFFD, as the spec's decoder
  does, one for each maximal invalid sequence.
- Without a `charset`, it's UTF-8. The HTML spec would look for a
  `<meta charset>` first, then guess from the user's locale.
- A `Content-Type` other than `text/html` is refused, and no
  `Content-Type` is taken as `text/html`.

Then the text is preprocessed for the tokeniser, as the HTML spec
says: each CRLF, and each CR on its own, becomes an LF.

### Tokenising

`html/tokeniser.cpp` is the HTML spec's tokeniser, every one of its
states (13.2.5.1 to 13.2.5.84), including processing instructions,
which the spec has added. Each call to `next()` runs the state machine
until a token comes out.

- Tokens are a `std::variant` of DOCTYPE, start tag, end tag, comment,
  character, processing instruction and end of file, with the fields
  the spec gives each. A DOCTYPE's name and identifiers are
  `std::optional`, as the spec tells missing apart from empty.
- A duplicate attribute is dropped, as the spec says.
- Character references use the spec's table of named references,
  generated into `html/entities.inc` from the WHATWG's
  `entities.json` by `html/make_entities.py`, and matched longest
  first, so `&notin;` is `∉` and `&notit;` is `¬it;`.
- Parse errors aren't reported; the tokeniser does what the spec says
  to after each one, and carries on.
- `<![CDATA[` starts a CDATA section only in SVG or MathML, which tree
  construction tells the tokeniser; elsewhere it's a bogus comment.

The tokeniser's state is also changed from outside, by tree
construction, after some start tags: to RCDATA for `title` and
`textarea`; to RAWTEXT for `style`, `xmp`, `iframe`, `noembed` and
`noframes`; to script data for `script`; and to PLAINTEXT for
`plaintext`. `noscript` stays in the data state, as tinybrowser runs no
scripts until stage 7.

### The page's text

Until stage 2 builds the tree, `main.cpp` stands in for tree
construction: it switches the tokeniser's state after those start
tags, and prints the character tokens, except those in `script`,
`style` and `title`. Each run of whitespace becomes one newline if it
holds one, and one space if not, so the page's text keeps roughly the
lines the HTML had. Stage 2 replaces it with the window.

## Stage 2: the DOM, layout and drawing

### Running it

```
tinybrowser/tinybrowser http://localhost:8080/
```

It opens a window showing the page, titled with the page's `<title>`
(or its URL if it has none). Clicking a link loads it in the same
window; Cmd-[ goes back to the page before; Cmd-Q quits. A page that
can't be loaded shows the error as its text, as Chrome shows an error
page in the tab rather than closing it.

### The DOM

`dom/` holds the document's nodes, as WHATWG DOM names them: the
document, doctypes, elements, text, comments, processing
instructions, and document fragments (for a `template`'s contents).
An element has a namespace (HTML, SVG or MathML), a local name and
attributes; an attribute may have a namespace and prefix too, as
`xlink:href` does.

- The document owns every node it creates, in one list, and the tree
  links them with plain pointers, so moving a node, as the parser does
  with misnested tags, is only relinking. Nodes live as long as their
  document, as in Blink, where the garbage collector frees them.
- Strings are code points (`std::u32string`), as everywhere else here.
  The DOM's are UTF-16; that matters once scripts can see them, in
  stage 7.

### Tree construction

`html/tree_builder.cpp` is the HTML spec's tree construction (section
13.2.6), with its names: the insertion modes, all 21; the stack of
open elements and its scopes; the list of active formatting elements
with its markers, its Noah's Ark clause and reconstructing; the
adoption agency algorithm; foster parenting for content misplaced in
tables; generating implied end tags; resetting the insertion mode; the
`template` insertion modes; and foreign content, so `<svg>` and
`<math>` and what's in them get their namespaces and their tag and
attribute names' proper case. It switches the tokeniser's state
itself now, in place of `main.cpp`.

What's left out, all of it for features tinybrowser doesn't have yet:

- Scripting: scripts don't run, so parsing never pauses for one, and
  the parser runs with scripting disabled, which makes `noscript`'s
  contents show.
- Fragment parsing (`innerHTML`), until stage 7.
- The parts that serve features from later in the spec's list: the
  Sanitizer API, custom elements, declarative shadow roots, and
  `template` patching (`<template for>`).
- Changing the encoding on a `<meta charset>`, as only UTF-8 is read.
- Copying the chosen `<option>` into a `<selectedcontent>`, which the
  option element does as it's inserted, not the parser; that's for
  stage 6.
- Quirks mode is worked out from the DOCTYPE and kept on the
  document, but nothing uses it until there's CSS, except the one rule
  in tree construction that needs it (`<table>` closing a `<p>`).

### Boxes

Before CSS there are no style sheets, so each element's `display` comes
from the HTML spec's Rendering section, the defaults its user agent
style sheet gives:

- None: `area`, `base`, `basefont`, `datalist`, `head`, `link`,
  `meta`, `noembed`, `noframes`, `param`, `rp`, `script`, `style`,
  `template`, `title`; any element with a `hidden` attribute (other
  than `hidden=until-found` and `embed`); `<input type=hidden>`; and a
  `dialog` without `open`.
- Block: `html`, `body`, `address`, `blockquote`, `center`, `dialog`,
  `div`, `figure`, `figcaption`, `footer`, `form`, `header`, `hr`,
  `legend`, `listing`, `main`, `p`, `plaintext`, `pre`, `search`,
  `xmp`, `article`, `aside`, `h1` to `h6`, `hgroup`, `nav`, `section`,
  `dir`, `dd`, `dl`, `dt`, `menu`, `ol`, `ul`, `li`, `fieldset`,
  `details` and `summary`. `li` is `list-item` in the spec; it has no
  marker until CSS.
- Tables: `table` and its parts are blocks until stage 5 lays tables
  out, so for now a table's cells stack down the page.
- Everything else, `button` and `input` included, is inline. Form
  controls are drawn as controls in stage 6.
- SVG and MathML elements are inline too, and any text in them shows,
  as nothing draws SVG or MathML.
- `pre`, `listing`, `plaintext` and `xmp` keep their whitespace and
  don't wrap (`white-space: pre`), as the Rendering section says.
- Links, `a` and `area` with an `href`, are blue (`#0000EE`) and
  underlined, the Rendering section's `:link` rule: the one piece of
  styling before CSS, so links can be seen to be clicked.

The box tree follows CSS 2.1's visual formatting model (section 9.2):
an element whose `display` is none makes no boxes, nor do its
children; a block's children are either all blocks or all inline,
with runs of inline content beside a block wrapped in anonymous block
boxes; and an inline element holding a block is broken around it, the
pieces each side in their own anonymous blocks.

### Layout

`layout/` lays the boxes out as CSS 2.1's normal flow does, with no
floats or positioning, and, until CSS, no margins, borders or padding:

- A block is as wide as the block it's in, the outermost as wide as
  the window, and as tall as what's in it; blocks stack down the page.
- Text is laid out in line boxes across the block, as CSS Text 3 says:
  whitespace collapses first (a run of spaces, tabs and newlines is one
  space, and spaces at the start and end of a line go), then lines
  break at spaces, before a word that won't fit. A word longer than
  the line overflows it. In `white-space: pre`, newlines break lines
  and nothing else does.
- Text is Times at 16px, in one size and weight until CSS. A line is as
  tall as the font's own line spacing (its ascent, descent and line
  gap, from CoreText): CSS 2.1 leaves `line-height: normal` to the
  browser.
- Layout gives each box its position and size, and each line its
  pieces of text, with the link each is in, if any, for clicking. These
  are kept on the boxes; Chromium keeps them apart, as the fragment
  tree.
- It runs again when the window is resized.

### Paint and the window

`paint/` walks the fragment tree and makes the display list: text to
draw at a point, in a colour, and lines for underlines.

`platform/` is the only Objective-C++: an `NSApplication` with a menu
(for Cmd-Q), an `NSWindow`, and a view that draws the display list
with CoreGraphics and CoreText. It measures text for layout with
CoreText too. It knows nothing of HTML; the rest talks to it through
`platform/platform.h`: run the window, set its title, redraw, and
callbacks for a new width, a click and going back.

- Scrolling: the scroll wheel and trackpad move the page, kept between
  the top and the bottom of what was laid out.
- Clicking: the click's point, plus the scroll, is found in the
  fragment tree; if it's on a link, the link's `href` is parsed against
  the document's URL and loaded. A `<base href>` is ignored.
- History: a list of the URLs visited, and where in it the window is.
  Going back loads the page again from the network, as there's no
  cache; a link followed after going back drops the pages ahead, as
  in Chrome.
- Following a link to the same page with another fragment loads it
  again from the top; scrolling to the fragment's element waits for
  later.

## Stage 3: CSS

Stage 3 replaces stage 2's hard-coded `display` table, Times-only text
and blue links with CSS: the browser's default style sheet, the page's
own, and the box model and flexbox to lay them out. `css/` holds
everything up to each element's computed style; `layout/` uses it.

### Parsing

`css/tokeniser.cpp` and `css/parser.cpp` are the CSS Syntax spec's
algorithms (Level 3, sections 4 and 5), with its names: the input is
preprocessed (CR, CRLF and FF become LF, NUL and surrogates U+FFFD),
tokenised into ident, function, at-keyword, hash, string, url, number,
percentage, dimension, whitespace and delimiter tokens and the rest,
then parsed into rules, declarations and component values (functions
and `()`, `[]` and `{}` blocks). Bad CSS is skipped exactly as the spec
says: an unknown property or a value that doesn't parse drops that one
declaration, a bad selector drops that one rule.

What's left out:

- At-rules are parsed, so they're skipped cleanly, but none applies:
  `@media`, `@import`, `@supports`, `@font-face`, `@layer` and the
  rest wait for a later stage.
- Nested style rules (CSS Nesting) are parsed but not applied.

### Where styles come from

- The default style sheet, `css/html.css`: the CSS the HTML spec's
  Rendering section gives, for the elements and properties tinybrowser
  supports, built into the binary and parsed once. It's the
  user-agent origin, as Chrome's `html.css` is. Stage 2's `display`
  table and blue links now come from here.
- Presentational hints, from old attributes, in `css/hints.cpp`, as
  the HTML spec's Rendering section maps them: `bgcolor`, `text`,
  `link` and the margin attributes on `body`; `align` on `div`, `p`
  and headings; `width`, `height` and `border` on `table`, `td`, `th`
  and `img`; `color` and `size` on `font`. As the HTML spec says, they
  enter the cascade as author-level declarations with zero
  specificity, before the page's own CSS.
- The page's style sheets: each `<style>` element's text, and each
  `<link rel=stylesheet href>`, fetched after the page and waited for
  before the first layout, in document order. A style sheet that
  fails to load is skipped.
- `style="..."` attributes, parsed as a block's contents.

### Selectors

`css/selectors.cpp` parses and matches Selectors Level 4's commonly
used core: type selectors and `*`; `.class` and `#id`; attribute
selectors (`[a]`, `=`, `~=`, `|=`, `^=`, `$=`, `*=`, with the `i` and
`s` flags); the descendant, `>`, `+` and `~` combinators; `:not()`,
`:is()` and `:where()`; and the pseudo-classes `:root`, `:empty`,
`:first-child`, `:last-child`, `:only-child`, `:nth-child()` and
`:nth-last-child()` (with `An+B`), `:first-of-type` and the rest of
that family, `:link` and `:any-link`, `:checked`, `:disabled` and
`:enabled`. A selector it doesn't know, `:hover` or `::before` among
them, makes its rule invalid, as browsers treat a selector they don't
support.

Matching runs right to left, from the element out through its
ancestors and siblings, as browsers do. Specificity is Selectors 4's:
IDs, then classes, attributes and pseudo-classes, then types, with
`:is()` and `:not()` taking their most specific argument's and
`:where()` none. In quirks mode, classes and IDs match ignoring ASCII
case, as Selectors says.

### The cascade

`css/cascade.cpp` finds each element's declarations and sorts them as
CSS Cascade Level 5 does: by origin and importance (normal
user-agent, then author, then important author, then important
user-agent), then whether they come from a `style` attribute (which
wins at the same importance), then specificity, then order of
appearance. There's no user style sheet, and no layers, animations or
transitions.

Then each property's value goes through CSS's value stages: the
cascaded value, or, without one, the parent's value for an inherited
property and the initial value otherwise; `inherit`, `initial`,
`unset` and `revert` as Cascade defines them; then the computed value,
with lengths in `em`, `rem` and the like turned into pixels and
keywords such as `bolder` resolved. Percentages stay percentages until
layout, which turns them into used values.

Custom properties (`--name`) are inherited, and `var()` is replaced at
computed-value time, with its fallback, as CSS Custom Properties 1
says. A `var()` that fails, or a cycle of them, makes the property
behave as `unset`, the spec's "invalid at computed-value time".

### Properties and values

The properties, each with its initial value, whether it's inherited,
and its shorthands:

- Display and the box model: `display` (`none`, `block`, `inline`,
  `inline-block`, `list-item`, `flex`, `inline-flex`, `flow-root`;
  `grid` and `inline-grid` from stage 4; the table values from stage
  5);
  `margin`, `padding`, `border` (widths, styles and colours, with
  every shorthand), `border-radius`, `width`, `height`, the `min-` and
  `max-` sizes, and `box-sizing`.
- Colour and backgrounds: `color`, `background-color` (and the
  `background` shorthand's colour; images wait), `opacity`.
- Fonts and text: `font-family`, `font-size`, `font-weight`,
  `font-style`, the `font` shorthand, `line-height`, `text-align`,
  `text-decoration` (`underline`, `overline`, `line-through`, with its
  colour), `white-space` (all five values), `list-style-type` and
  `list-style-position`.
- Flexbox: `flex-direction`, `flex-wrap`, `flex-flow`, `flex-grow`,
  `flex-shrink`, `flex-basis`, `flex`, `order`, `justify-content`,
  `align-items`, `align-self`, `align-content`, and `gap`, `row-gap`
  and `column-gap`.
- Custom properties.

Values, from CSS Values 4 and CSS Color 4: lengths in `px`, `em`,
`rem`, `ex` and `ch` (half an em each, CSS Values' fallback for when
the font isn't measured), `vw` and `vh`, and `pt`, `pc`,
`in`, `cm`, `mm` and `Q`; percentages; numbers; colours as hex (3, 4,
6 or 8 digits), `rgb()` and `rgba()`, `hsl()` and `hsla()` (both the
comma and space syntaxes), the 148 named colours, `transparent`,
`currentColor`, and the system colours the default style sheet uses
(`Canvas`, `CanvasText`, `LinkText` and the like); and the CSS-wide
keywords. `calc()` waits.

Fonts: `font-family` is a list, tried in order with CoreText:
`serif` is Times, `sans-serif` Helvetica, `monospace` Menlo,
`system-ui` and `-apple-system` the system font (San Francisco), and
any other name an installed family. A weight of 600 or more is bold,
and `italic` and `oblique` italic. The keyword sizes are CSS Fonts 4's
scale around `medium`, 16px.

### Layout with the box model

Layout, from stage 2, now follows CSS 2.1's box model and visual
formatting rules for the properties above:

- Block widths as CSS 2.1 section 10.3.3 has them: margins, borders,
  padding and width add up to the containing block's width, with
  `auto` margins centring a block of fixed width; `min-width` and
  `max-width` (10.4); `box-sizing`.
- Heights: content height for `auto`, else the given height, with
  `min-height` and `max-height` (10.6.3, 10.7). A percentage height
  counts only where the containing block's height is fixed.
- Vertical margins collapse as CSS 2.1 section 8.3.1 says: between
  siblings, between a block and its first or last child when no
  border, padding or clearance separates them, and through empty
  blocks.
- Inline formatting: text in each run's own font and colour; inline
  elements' horizontal margins, borders and padding take room on the
  line, and their backgrounds and borders are drawn on each line they
  cover; a line is tall enough for every inline box on it, each
  centred in its `line-height` with half the leading above and half
  below, aligned at the baseline (CSS 2.1 section 10.8). Other
  `vertical-align` values wait.
- `text-align` (`left`, `right`, `center`, `justify`, `start`, `end`);
  `text-decoration` drawn across the decorating box's text and its
  inline descendants', as CSS Text Decoration 3 propagates it.
- `inline-block`: laid out as a block of shrink-to-fit width (CSS 2.1
  section 10.3.9) sitting on the line, its baseline that of its last
  line.
- List items: a marker outside the box, to the left of its first line,
  for `disc`, `circle`, `square`, `decimal`, `lower-alpha`,
  `upper-alpha`, `lower-roman` and `upper-roman`, counted among the
  list's items.
- Flexbox: CSS Flexible Box Layout 1's layout algorithm (section 9), in
  its order: flex items (with anonymous ones around text), `order`,
  the flex base and hypothetical main sizes, collecting items into
  lines, resolving flexible lengths with freezing, cross sizes with
  baseline alignment and stretching, `justify-content` and auto
  margins, `align-items` and `align-self`, `align-content`, and `gap`.
  A flex item's automatic minimum size is its min-content width.
- Floats and positioning (`float`, `position`) are later work: a
  floated or positioned element is laid out in normal flow.

### Paint

The display list gains backgrounds (with rounded corners), borders
(solid, dashed, dotted and double; `groove`, `ridge`, `inset` and
`outset` are drawn solid), text in a font and colour, list markers,
text decorations, and an opacity group around an element with
`opacity` below 1, all in CSS 2.1's painting order for blocks in
normal flow: each box's background and border, then its children, then
its text.

## Stage 4: grid

CSS Grid Layout Level 1, all of it but absolutely positioned items
(there's no positioning yet), in `layout/grid.cpp`, with its names.
Subgrid and masonry are later levels.

### Properties

- `display: grid` and `inline-grid`, which stage 3 made `block` and
  `inline-block`.
- `grid-template-columns` and `grid-template-rows`: `none` or a track
  list: lengths, percentages, `fr`, `auto`, `min-content`,
  `max-content`, `minmax()`, `fit-content()`, `repeat()` with a count
  or with `auto-fill` or `auto-fit`, and line names in `[...]`.
- `grid-template-areas`: strings of named and `.` cells; each name must
  make a rectangle, or the declaration is invalid. Each area names the
  lines at its edges `name-start` and `name-end`.
- `grid-auto-columns`, `grid-auto-rows` (one or more track sizes,
  repeated for implicit tracks) and `grid-auto-flow` (`row` or
  `column`, and `dense`).
- `grid-row-start`, `grid-row-end`, `grid-column-start` and
  `grid-column-end`: `auto`, a line number (negative counts from the
  end of the explicit grid), a name, a name with a number, or `span`
  with a number or a name.
- `justify-items` and `justify-self`, beside the existing
  `align-items` and `align-self`; and `justify-content` and
  `align-content` across the grid's tracks.
- The shorthands `grid-row`, `grid-column`, `grid-area`,
  `grid-template` and `grid`, as section 7.4, 7.8 and 8.4 expand them.

### Grid items

As section 6 says: each child element is an item, its `display`
blockified; each run of text is wrapped in an anonymous item, unless
it's only whitespace; items are in `order`-modified document order.

### Layout

In section 11's order:

1. Placement (section 8.5): items with definite rows and columns
   first; then items locked to a row; then the implicit grid's
   columns; then the rest, by the auto-placement cursor, sparse or
   dense, creating rows (or columns, for `grid-auto-flow: column`) as
   needed. Conflicting lines are fixed as section 8.3.1 says.
   `auto-fill` repeats as many times as fit the container's width,
   or its `max-width`; `auto-fit` then collapses the repeated tracks
   no item is in.
2. The track sizing algorithm (sections 11.3 to 11.8), for columns
   then rows: initialise base sizes and growth limits; resolve
   intrinsic sizes from single-track items, then spanning items in
   order of span, distributing extra space with its limits and the
   infinitely growable rule; maximise tracks; expand `fr` tracks by
   finding the size of an `fr`; stretch `auto` tracks. Gaps are fixed
   tracks. Rows use the columns' sizes for each item's width. Section
   11.1 then sizes the columns again if an item's min-content width
   changed with its height; nothing's width depends on its height in
   tinybrowser, so that pass is never needed and isn't there.
   Space spread across flexible tracks goes by their flex factors,
   even where they sum to under 1, where the spec shares part of it
   equally.
3. Items' automatic minimum sizes are their content-based minimum
   size where section 6.6 says (they span an `auto`-minimum track, and
   no flexible ones if they span several), else 0.
4. Each item is laid out in its grid area: stretched where its
   alignment is `normal` or `stretch` and its size is `auto`,
   fit-content otherwise; auto margins take free space first; then
   `justify-self` and `align-self` place it. Baseline alignment in
   the block axis shares a baseline across a row, shimming items as
   section 11.5 says; in the inline axis, which horizontal text has no
   baseline in, `baseline` falls back to `start`. An item whose size
   depends on an intrinsically sized track doesn't take part, as
   sections 10.3 and 10.4 say.
5. `justify-content` and `align-content` place the tracks in the
   container, spreading gaps for the `space-*` values.

A grid container's `auto` height is its rows' sum (section 5.2); its
min-content and max-content widths are its columns' sums when sized
under those constraints, for shrink-to-fit and flex items. Its first
baseline is its first row's, from the first item there with one.

## Stage 5: tables

CSS Tables Level 3's algorithms, in `layout/table.cpp`, with its names.
It's an Editor's Draft marked "not ready for implementation", but it's
the only full definition: CSS 2.1 leaves automatic table layout to the
browser (section 17.5.2.2 is non-normative), and Tables 3 says in
places that it changes CSS 2.1 to match what browsers do. Which slots
each cell covers is the HTML spec's "forming a table" algorithm
(section 4.9.12.1), which Tables 3 uses. `visibility: collapse` waits
for `visibility`.

### Properties and defaults

- `display`'s table values, which stage 3 made blocks, now make table
  boxes.
- `table-layout` (`auto` or `fixed`), `border-collapse` (`separate` or
  `collapse`), `border-spacing` (one or two lengths), `caption-side`
  (`top` or `bottom`) and `empty-cells` (`show` or `hide`), with their
  initial values and inheritance as Tables 3 gives them.
- `vertical-align` on table cells: `baseline`, `top`, `middle` and
  `bottom` (any other value is `baseline` there, as Tables 3 says).
  It doesn't yet apply to inline boxes.
- The default style sheet gets the HTML spec's table rules (section
  15.3.8): `border-spacing: 2px`, `border-collapse: separate`, cells'
  1px padding, `th` bold and centred, captions centred, and rows and
  row groups `vertical-align: middle` and inherited from there.
  The spec centres a `th` only where its parent's `text-align` is the
  initial value; here `th` is simply `text-align: center`.
- Presentational hints, from the same section: `cellspacing` and
  `cellpadding` on `table`; `width` and `height` on `table`, `col`,
  row groups, `tr`, `td` and `th`; `align` and `valign` on row groups,
  rows and cells; `nowrap` on cells; `bgcolor` on all of them;
  `bordercolor` on `table`; `align=bottom` on `caption`; and
  `align=center` on `table` (`left` and `right` float it, which waits
  for floats). `background` attributes wait for background images.

### Boxes

As Tables 3 section 2.2 fixes them up:

1. Irrelevant boxes go: whatever's inside a column, anything but
   columns in a column group, and whitespace-only text between table
   parts or at the start or end of one.
2. Missing children get anonymous wrappers: rows around a table's or
   row group's stray children, cells around a row's.
3. Missing parents too: rows around stray cells, and tables (or
   inline tables, inside inline content) around stray rows, row
   groups, columns and captions.
4. Each table gets a table wrapper box, a block (or an inline-block for
   `inline-table`), holding its captions and its table grid box. The
   table's margins go on the wrapper, as section 3.6.1 says.

Anonymous boxes made here take no styling but inherited values.

### Layout

In section 3.2's order:

1. The grid: the HTML forming-a-table algorithm over the rows, row
   groups (the first `thead` first, the first `tfoot` last), columns
   and cells, with `colspan`, `rowspan` (`rowspan=0` reaching the end
   of its row group) and `span`; boxes from other elements act like
   their HTML equivalent without attributes. Then track merging (rows
   only in fixed mode), then anonymous cells fill empty slots.
2. Column measures (section 3.8): each column's min-content and
   max-content widths and intrinsic percentage, from cells of span 1,
   then of growing spans, and from columns and column groups;
   constrainedness; in fixed mode, only the first row, by their
   widths.
3. The table's width (3.9.1): from its `width`, or the columns' sum up
   to the containing block's width for `auto`, at least GRIDMIN and the
   captions' widths; then distributed (3.9.3) through the four sizing
   guesses, or past them by the excess width rules, or by fixed mode's
   simpler rules.
4. Heights (3.10): each row laid out once with its cells at their
   columns' widths, its height from its cells' heights and baselines;
   spanning cells' heights shared over their rows as column measures
   share widths; then a definite table height distributed over the
   rows as 3.10.5 says.
5. Cells aligned in their rows by `vertical-align`, and given extra
   padding to fill the rows they span; then everything positioned
   (3.11), captions above or below the grid.

A table's baseline is its first row's.

Where tinybrowser does less than Tables 3 says:

- Empty slots get no anonymous cells (section 3.4). Such a cell would
  draw nothing and have no border, so leaving the slot empty looks the
  same.
- Cells spanning several rows share what they need over those rows by
  the rows' heights so far, not through 3.8.3's full formulas, which
  Tables 3 itself says still need importing for heights.
- Percentage heights inside cells aren't resolved in a second pass
  (3.10.6); they stay auto.
- On the table's edges, cells' borders are harmonised with the table's
  before borders are halved, so the table's border can win an edge.

### Borders

- Separated (3.5.2): `border-spacing` between cells and around the
  edge, and with `empty-cells: hide`, no border or background on a
  cell with nothing in it.
- Collapsed (3.7): for each cell's right and bottom border, the borders
  it meets are harmonised by section 3.7.1.3's specificity (`hidden`
  first, then the widest, then by style: double, solid, dashed,
  dotted, ridge, outset, groove, inset, none), the rows, columns and
  their groups along that edge taking part too; each cell's border is
  half the winning width, drawn at the full width centred on the edge
  (5.3.3.1); the table's own border is half the widest of its edge
  cells' and isn't drawn. The table's padding, its `border-spacing`
  and all `border-radius` are ignored. `inset` draws as `ridge` and
  `outset` as `groove`, here both solid.

### Paint

The table's background and border are drawn around the grid, not the
captions (5.3.1). Each cell draws, beneath its own background, those
of its column group, column, row group and row, each placed as if it
were the whole group's (5.3.2); anonymous cells from the fixup draw no
background. Cells paint in document order.

## Stage 6: forms

Form controls you can click, type in and submit, following the HTML
spec's forms sections, with each control built as Blink builds it. The
elements and their state are in `forms/`, typing in a text control in
`editing/`, as Blink's `core/html/forms/` and `core/editing/` are.
Scripts, and the events forms fire (`submit`, `input`, `change`,
`invalid`, `focus` and the rest), come in stage 7.

### The elements

The tree builder creates `form`, `input`, `textarea`, `select`,
`option`, `button`, `label` and `fieldset` elements as classes of
their own, as the HTML spec gives each element an interface (Blink's
`HTMLInputElement` and the rest), each holding the state the spec
gives it:

- **Form owner:** the form the parser's form element pointer points
  to when the parser makes the element, as the spec's "reset the form
  owner" says; else the form a `form` attribute names by ID; else the
  nearest form ancestor.
- **`input`:** its type, from `type` (text, search, tel, url, email,
  password, number, checkbox, radio, hidden, submit, reset or button;
  a missing or unknown type is text, and date, time, colour, range,
  file and image inputs are text fields too); its value and dirty
  value flag; its checkedness and dirty checkedness flag; and its user
  validity. A value is sanitised as its type says: newlines stripped
  for text, search, tel and password; those and leading and trailing
  whitespace for url and email (with `multiple`, each comma-separated
  address trimmed); a number that isn't a valid floating-point number
  becomes the empty string.
- **`textarea`:** its raw value, from its text content, with its dirty
  value flag. Its API value has newlines normalised to LF.
- **`select` and `option`:** each option's selectedness and dirtiness,
  with the spec's selectedness setting algorithm: in a select without
  `multiple`, all but the last selected option are deselected, and with
  none selected the first enabled one is. Its value is the first
  selected option's value (its `value` attribute, else its text with
  whitespace stripped and collapsed).
- **`button`:** its type, `submit` (the default, and for unknown
  values), `reset` or `button`.
- **Disabled:** a control with `disabled`, or inside a disabled
  `fieldset` but not in that fieldset's first `legend`.

The state is set up once the page is parsed, from the attributes and
children as they are then, as the spec's reset algorithm sets it.
Changing attributes later, and the spec's steps for that, come with
scripts in stage 7.

### Shadow trees

As in Blink, each control draws its contents from a user-agent shadow
tree: nodes of its own that the page can't see, attached to the
control (its shadow host). They're in `dom/` as a `ShadowRoot` node
kind. Blink's trees, which tinybrowser makes the same way:

| Control | Its shadow tree |
|---|---|
| Text fields (text, search, tel, url, email, password, number) | a placeholder `div` (when it has `placeholder`), then the inner editor, a `div` holding the value as one text node |
| `textarea` | the same |
| submit, reset and button inputs | a text node: the value, or "Submit" or "Reset" (Chrome's default labels) |
| `select` | an inner `div` holding the selected option's label |
| checkbox and radio | none: they're drawn by the theme |

A `<button>` has no shadow tree; its children show as usual. A text
node in a control's tree is updated in place when its value changes.

Building boxes, layout and paint walk the flat tree: a shadow host's
shadow tree takes the place of its children, which aren't shown, as
a user-agent shadow root has no slot.

Elements in a shadow tree carry a pseudo-element name, as Blink's do
(its "shadow pseudo ID"), for style sheets to reach them by.

### Styles

- **Shadow trees in the cascade:** an element in a shadow tree
  inherits from its parent there, the top ones from the host. The
  default style sheet's rules match inside shadow trees, but a
  combinator never crosses out of one. The page's rules reach a shadow
  element only through a pseudo-element: `::placeholder` (and Blink's
  old name for it, `::-webkit-input-placeholder`) matches the
  placeholder `div` of an element the rest of the selector matches.
  Blink styles the inner editor and the select's inner `div` from C++;
  tinybrowser writes those styles in `css/html.css` instead, under
  pseudo-element names of its own (`::-internal-inner-editor`,
  `::-internal-menu-list-inner`) that only the default style sheet
  uses.
- **Pseudo-classes:** `:checked` now follows checkedness and
  selectedness, not the attributes; and new ones from Selectors 4 and
  the HTML spec: `:focus`, `:focus-visible`, `:focus-within`,
  `:placeholder-shown`, `:required` and `:optional`, `:read-only` and
  `:read-write`, `:valid` and `:invalid`, `:user-valid` and
  `:user-invalid`.
- **Properties:** `outline` (`outline-style`, with `auto`;
  `outline-width`, `outline-color` and `outline-offset`) for focus
  rings; `overflow` (`visible`, `hidden`, `clip`, `scroll` and
  `auto`), which clips a box's contents at its padding box, with no
  scrollbars (macOS's overlay scrollbars take no room either); and
  Blink's `-webkit-text-security` (`none` or `disc`), which draws each
  character as a bullet, for password fields.
- **The default style sheet** gets Chrome's `html.css` rules for the
  controls: text fields' `1px 0` padding and `2px inset #767676`
  border; checkboxes' `3px 3px 3px 4px` and radios' `3px 3px 0 5px`
  margins; the placeholder's colour, `#757575`; password fields'
  `-webkit-text-security: disc`; buttons' and button inputs' `1px 6px`
  padding, `2px outset ButtonBorder` border and centred text;
  `select`'s `1px solid #767676` border; and the focus ring,
  `:focus-visible { outline: auto 1px -webkit-focus-ring-color }` with
  `outline-offset: 0` on text fields, textareas and selects and `2px`
  on checkboxes and radios; and its colours for disabled controls.
  Chrome's theme gives checkboxes and radios no border, padding or
  background, which `html.css` writes as rules; and a textarea scrolls
  its text (`overflow: auto`).

### Sizes

A control's size, where its `width` or `height` is `auto`, is the one
Blink gives it (its `DefaultIntrinsicContentInlineSize` and
`DefaultIntrinsicContentBlockSize`), for the content box:

- **Text fields:** `size` (20 if missing or invalid) times the font's
  average character width, plus the maximum character width less the
  average, rounded up; as tall as the inner editor's line height. A
  number field with `min` and `max` is sized instead for the most
  digits before and after the point among `min`, `max` and `step`. On
  macOS Blink takes the average width as that of `x` and the maximum
  as the font's ascent. For the font families Blink lists as having no
  valid average width, Helvetica among them, it uses the width of `0`
  and adds no maximum.
- **`textarea`:** `cols` (default 20) times the average character
  width, rounded up; `rows` (default 2) times the line height.
- **Checkboxes and radios:** 13 by 13 pixels.
- **`select`:** the widest option's label in the select's font,
  rounded up, plus Blink's theme padding: 4px at the start, and 1px
  plus a 15px arrow at the end. Its height is the font's height plus
  1px above and below.

A control that's a block in normal flow keeps its own width, not its
container's; in flex and grid layout it's stretched like any item.

A text field's and a button's contents are centred vertically when the
control is taller than they are, as Chrome's `-internal-align-content-block:
center` does; here it's `align-content: center`, which CSS Box
Alignment 3 lets block containers have. An inner editor is at least a
line tall, with a line more after a final newline, as the placeholder
`<br>` Blink adds makes it. A text field's baseline is its text's, even
empty; a textarea's is its bottom margin edge, as a scroll container's
is (CSS 2.1 section 10.8.1).

### Paint

- A checkbox is a 13px square with a 1px grey border and rounded
  corners, filled with the accent colour and a white tick when
  checked; a radio is a circle, with a dot when checked. Disabled ones
  are drawn faded.
- A select draws a down arrow in its end padding.
- `outline` is drawn outside the border box, `outline-offset` away,
  after the box's contents. `auto` draws as a 2px rounded ring in
  macOS's keyboard focus colour.
- A focused text control draws its selection in the `Highlight`
  colour behind its text, and its caret: a 1px bar in the text's
  colour, as tall as the line, blinking every half second and staying
  solid while you type.

### Focus

- **What can be focused:** as the HTML spec lists it: `a` with `href`,
  `button`, `input` that isn't hidden, `select`, `textarea`, and any
  element with a `tabindex`, unless it's disabled or not shown.
- **Clicking** focuses the nearest focusable element at that point,
  or, with none, leaves nothing focused.
- **Tab and Shift-Tab** go through the sequential focus order: elements
  with a positive `tabindex` first, by value, then those with `0` or
  none, in tree order; a negative `tabindex` is skipped. Past either
  end, focus goes round to the other end, as the window has no
  controls of its own to go to. Tabbing into a text control selects
  its text, as macOS fields do.
- **`autofocus`:** after a page loads, the first element with it is
  focused.
- **`:focus-visible`** follows Selectors 4's suggested heuristics: a
  focused text field or textarea always matches; any other focused
  element matches if focus came from the keyboard, not the mouse.

### Activation

A click goes to the element under the pointer, and from there to the
nearest element with activation behaviour, through shadow hosts, as
the HTML spec's click dispatch finds it. A disabled control ignores
clicks. Each does what the spec says:

- A link is followed.
- A submit button (a `<button>` of type submit, or a submit input)
  submits its form owner; a reset button resets it.
- A checkbox flips its checkedness. A radio is checked, and every
  other radio in its group (the same form owner and the same
  non-empty `name`) unchecked.
- A `label` activates its labeled control (the element its `for`
  names, or else its first labelable descendant), as a click on it
  would, unless the click was on interactive content inside the label.
- A `select` opens its drop-down.

Keys do the same for the focused element: Space activates a button,
checkbox or radio; Enter activates a button or link, and in a text
field submits its form implicitly.

### Typing

Typing goes through Cocoa's text input: the window's view calls
`interpretKeyEvents:`, and Cocoa answers with text to insert or a
standard editing command (`moveLeft:`, `deleteBackward:` and the
rest), so macOS's key bindings work, including dead keys such as ⌥E.
Typing into the focused text control:

- **Selection:** a start and an end in the value, and which end moves.
  The caret is a selection whose ends are the same. Positions are code
  points.
- **Commands:** inserting text (replacing the selection);
  `deleteBackward:` and `deleteForward:`, and by word and to the
  line's start; moving left, right, up and down; by word with ⌥ and to
  the line's or the text's ends with ⌘; each moving the selection's end
  with Shift; `selectAll:`; and `cut:`, `copy:` and `paste:` with the
  system clipboard, as plain text, from the window's Edit menu. In a single-line field, up and down
  go to the start and end, as macOS fields do; in a number field they
  step the value by `step`, as Blink does.
- **Mouse:** a click puts the caret at the nearest character boundary;
  dragging or Shift-clicking extends the selection; a double click
  selects a word, a triple click all of it.
- **Filtering:** text inserted into a single-line field loses its
  newlines; a number field keeps only `0123456789.Ee-+`, as Blink's
  number field does; `maxlength` stops typing past it.
- **Scrolling:** the inner editor scrolls to keep the caret in view,
  sideways in a field and up and down in a textarea, where the wheel
  scrolls it too.
- A password field's value can't be copied or cut.

Each change updates the inner editor's text node and sets the dirty
value flag, then the page is styled, laid out and painted again.

### The select drop-down

Clicking a select, or Space or Enter while it's focused, opens a list
of its options drawn over the page under it (above it if there's no
room below), each disabled option greyed and each `optgroup`'s label
in bold. Moving the pointer or the arrow keys highlight an option, and
a click or Enter chooses it; Escape or a click outside closes the list.
While it's closed, the arrow keys change the selected option directly.

### Validation

Constraint validation as the HTML spec defines it, for each control
that isn't barred (hidden inputs, reset and plain buttons, disabled
controls, read-only text controls, and anything in a `datalist`):

- **valueMissing:** `required` with an empty value; for a checkbox,
  unchecked; for a radio, no radio in its group checked; for a select,
  no option selected, or only the placeholder label option.
- **typeMismatch:** an email field whose value isn't a valid email
  address (the spec's grammar), or with `multiple` a valid list of
  them; a url field whose value isn't an absolute URL.
- **tooLong** and **tooShort:** against `maxlength` and `minlength`,
  only once the user has edited the value, as the spec says.
- **rangeUnderflow**, **rangeOverflow** and **stepMismatch:** a number
  field's value against `min`, `max` and `step` (default 1, its base
  `min` or else the `value` attribute, or 0).
- **badInput:** a number field whose text isn't a valid floating-point
  number.

Submitting a form validates it interactively: if any control is
invalid, the first one is focused, scrolled into view, and a bubble
under it shows Chrome's message for its first failing state, such as
"Please fill out this field." or "Please include an '@' in the email
address. 'shop' is missing an '@'."; the bubble goes at the next click
or key. Submitting marks every control's user validity, as does
leaving a control after editing it, which is when `:user-invalid`
starts to match.

### Submitting

The HTML spec's form submission algorithm, without its events:

1. Validate the form, unless it has `novalidate` or the submit button
   has `formnovalidate`.
2. Construct the entry list, in tree order: skip controls that are
   disabled, buttons that aren't the submitter, unchecked checkboxes
   and radios, and controls without a `name`; a checkbox or radio
   without `value` sends `on`; a select sends each selected option; a
   control with `dirname` adds its direction, `ltr`.
3. The action (the submitter's `formaction`, else the form's `action`,
   else the page's URL), method (`formmethod`, else `method`: `get`,
   the default, or `post`; `dialog` closes nothing, as there are no
   dialogs) and encoding type (`formenctype`, else `enctype`), each
   parsed as the spec says.
4. For `http:`, GET puts the pairs in the action's query, replacing
   it; POST sends them as the body. The body is encoded as the
   encoding type says: `application/x-www-form-urlencoded`, the
   default, with the URL spec's serialiser (its percent-encode set,
   and spaces as `+`); `multipart/form-data`, as RFC 7578 and the
   HTML spec's rules say, with a random boundary; or `text/plain`.
   Newlines in names and values become CRLF first. Other schemes
   aren't loaded, as everywhere in tinybrowser.
5. Navigate to it, as following a link does.

Implicit submission, from Enter in a text field: the form's default
button (its first submit button) is clicked if it isn't disabled; with
no submit button, the form is submitted if it has at most one field
that blocks implicit submission (a text-like input).

Resetting a form runs each control's reset algorithm: values back to
their attributes, checkedness to `checked`, options to `selected`, and
the dirty flags and user validity cleared.

### Requests and history

- `net::fetch` takes a request: a method, a URL, headers and a body.
  A POST adds `Content-Type`, `Content-Length` and, as Fetch says for
  a request that isn't a GET or HEAD, `Origin`, the page's origin.
- Redirects follow Fetch's HTTP-redirect fetch: a 301 or 302 to a POST,
  or a 303 to anything but a GET or HEAD, becomes a GET with no body
  and without its `Content-` headers; 307 and 308 keep the method and
  body.
- Each history entry keeps its request. Going back to a page that came
  from a POST asks first, in a "Confirm Form Resubmission" dialog;
  resending repeats the POST, cancelling stays put.

### Where tinybrowser does less than Blink and the spec

- No spin buttons on number fields and no clear button on search
  fields; the arrow keys still step a number field.
- A select with `multiple` or a `size` above 1 is drawn as a drop-down
  too, choosing one option at a time; list boxes wait.
- `pattern` waits for stage 7's regular expressions.
- No input methods beyond dead keys (no marked text), no undo, no drag
  and drop, and the caret moves by code point, not grapheme cluster.
- No textarea resize handle, no `appearance`, `accent-color`,
  `caret-color` or `field-sizing`, and no autofill or spellchecking.
- A form's `target` is ignored: everything loads in the one window.
- Arrow keys don't move between the radios of a group.

## Stage 7: JavaScript

The engine in `js/`, which knows nothing of the browser, as V8 knows
nothing of Blink; and the browser's side in `bindings/`: the DOM's
objects for scripts, running scripts in pages, and the event loop.
Scripts run in strict mode, classic ones included, so sloppy mode's
quirks are left out (`with`, implicit globals, `arguments` aliasing
parameters, `this` coerced to an object).

### The engine's parts

ECMAScript's own names are used throughout: completion records,
environment records, the abstract operations (`ToPrimitive`,
`OrdinaryGet`, `Call`, `Construct` and the rest) and the objects'
internal methods.

- **Tokeniser** (`js/lexer.cpp`): the lexical grammar (section 12):
  identifiers, keywords, punctuators, numbers (decimal, hex, octal,
  binary, with `_` separators), strings and template pieces with their
  escapes, regular expression literals, comments, and line
  terminators, remembered for automatic semicolon insertion. Whether a
  `/` starts a regular expression is the parser's to say, as the
  grammar's goal symbols make it. Identifiers may hold any non-ASCII
  letter, not just Unicode's ID_Start and ID_Continue, whose tables
  aren't carried.
- **Parser** (`js/parser.cpp`): recursive descent over the syntactic
  grammar (sections 13 to 16) into a tree, with automatic semicolon
  insertion (12.10). Arrow function parameters and destructuring
  assignment are parsed first as the expressions they look like, then
  reinterpreted, as the spec's cover grammars do. Early errors are
  reported as `SyntaxError`s where they're cheap to find: duplicate
  `let` bindings, `await` and `yield` where they can't be, `break`
  outside a loop.
- **Interpreter** (`js/interpreter.cpp`): walks the tree, as the
  spec's runtime semantics evaluate it. Throws are C++ exceptions
  carrying the thrown value; `return`, `break` and `continue` are
  completion records.

### Values and the heap

- A value is one of ECMAScript's types: undefined, null, a boolean, a
  number (a double), a string, a symbol or an object. Strings are
  UTF-16, as the spec defines them, so `length` and indexing count
  code units; text crossing to the DOM is converted.
- Strings, symbols, objects and environments live in the engine's
  heap, freed by a mark-and-sweep collector. It runs only between the
  event loop's tasks, after enough has been allocated. Its roots are
  the realm (the global object and the intrinsics), the job and task
  queues, what the browser holds (wrappers and event listeners), and
  the stacks of suspended generators and async functions (below).
- A function's stack is the native one, checked against a limit, so
  deep recursion throws a `RangeError` ("Maximum call stack size
  exceeded", as V8 says) instead of crashing.

### Objects

Ordinary objects and the exotic ones the spec defines, each with the
internal methods (`[[GetOwnProperty]]`, `[[DefineOwnProperty]]`,
`[[Get]]`, `[[Set]]`, `[[Delete]]`, `[[OwnPropertyKeys]]`) as section
10 gives them: arrays (with `length`), strings, bound functions,
arguments objects (unmapped, as in strict mode), and functions, both
ones written in JavaScript and built-in ones written in C++. Own keys
come in the spec's order: integer indexes ascending, then strings,
then symbols, each in the order they were added. Arrays keep their
elements in a vector while they're dense.

### Generators and async functions

A tree-walking interpreter can't pause in the middle of evaluating a
function and return to its caller, so each generator and each call of
an async function runs on a thread of its own. Only one thread ever
runs at a time: resuming one hands control to it and waits until it
yields, awaits or finishes. It's a coroutine built from threads.
Stage 9's bytecode replaces this with suspended frames of its own, as
V8's generators are.

A suspended generator's values are on its own stack, which the
collector can't follow exactly, so it scans those stacks
conservatively: any word that's the address of something in the heap
keeps that thing alive, as JavaScriptCore scans stacks. Registers are
saved onto the stack before it suspends, so none are missed. Lists of
values the interpreter is building, which live outside the stack, are
registered with the collector while they exist. A generator that's
collected while suspended has its thread unwound without running any
more of its code, `finally` blocks included.

### Promises and jobs

Promises as section 27.2 defines them. Their reactions are jobs the
engine hands to the host (HostEnqueuePromiseJob), which the browser
puts on its microtask queue. A rejection with no handler by the time
the microtask queue empties is reported as Chrome reports it:
"Uncaught (in promise)".

### The library

The global object's functions (`parseInt`, `parseFloat`, `isNaN`,
`isFinite`, `encodeURI(Component)` and `decodeURI(Component)`), and
the built-in objects with their constructors and prototypes:
`Object`, `Function`, `Boolean`, `Symbol` (with the well-known
symbols), the `Error` types, `Number`, `Math`, `String`, `Array`,
`Map`, `Set`, `WeakMap`, `WeakSet`, `JSON`, `Promise`, `RegExp`,
`Date`, the iterator prototypes, and generators' and async functions'
objects. Each method follows its section's steps.

- Numbers become strings as Number::toString says: the shortest digits
  that read back as the same number, with an exponent past 21 digits
  or before 7 leading zeros.
- `Date` keeps a time value in milliseconds and uses the system's time
  zone through the C library. It parses the spec's date time string
  format and what `Date.prototype.toString` and `toUTCString` write.
- `Array.prototype.sort` is a stable merge sort, as the spec requires.

### Regular expressions

`js/regexp.cpp` parses a pattern by the spec's grammar (section 22.2)
with the `d`, `g`, `i`, `m`, `s`, `u` and `y` flags: classes, escapes,
groups (named and not), backreferences, lookahead and lookbehind, and
greedy and lazy quantifiers. It compiles the pattern to a tree of
nodes and matches with backtracking, as V8's Irregexp does; matching
gives up with an error after too many steps rather than run forever.
The `i` flag compares characters by Unicode's simple case folding,
from `js/case_folding.inc`, which `js/make_case_folding.py` writes from
Unicode's `CaseFolding.txt`, as the spec's Canonicalize uses it.

### Modules

Source text module records, as section 16.2 defines them: parsing
finds the imports and exports; linking resolves each import to the
binding it names, through re-exports and `export *`; evaluating runs
each module once, its dependencies first, in the depth-first order the
spec's InnerModuleEvaluation gives. `import()` returns a promise for
the module's namespace object. `import.meta.url` is the module's URL.
The host fetches the modules (HostLoadImportedModule).

### Scripts in a page

As the HTML spec's "scripting" section says, when the parser reaches
a script's end tag:

- **A classic script** without `defer` or `async`: the parser pauses,
  the script is fetched if it has a `src`, run, and parsing goes on,
  so it sees the document as far as it's been parsed.
- **`defer`** classic scripts and **module scripts** (deferred unless
  `async`): fetched, and run in order once parsing ends.
- **`async`** scripts run as soon as they're fetched, as tasks.
- **Inline module scripts** are fetched along with their imports and
  run with the deferred ones.

When parsing ends: the deferred scripts run, `DOMContentLoaded` fires
at the document, then `load` at the window. `document.write` isn't
supported. Fetching is done as stage 1's client does it, which blocks
the window while it waits.

### The event loop

As the HTML spec's event loop: take a task (a click, a timer, a
fetch's reply, a script to run), run it, run every microtask, then
update the rendering: style, layout and paint again if anything
changed. Tasks are run from Cocoa's run loop, one at a time.
`setTimeout` and `setInterval` make timer tasks (nested more than five
deep, clamped to at least 4ms, as the spec says), and `queueMicrotask` adds a microtask.

### The bindings

Each DOM interface is written in Web IDL in `bindings/*.idl`, in a
subset: interfaces with inheritance, attributes (`readonly`,
`[Reflect]`), operations with optional and variadic arguments,
indexed and named getters, constructors, `[SameObject]`,
`[LegacyUnforgeable]` for `location`, dictionaries, callback
functions and namespaces. `bindings/generate.py` turns them into C++,
as Blink's bindings generator does: a prototype object per interface,
chained as the interfaces inherit; accessor properties for attributes
and methods for operations on it; and Web IDL's conversions of
arguments (`DOMString`, `boolean`, numbers, nullable and optional
types, dictionaries, callbacks). The C++ each binding calls is written
by hand.

Each node gets one wrapper object, made when a script first sees it
and kept as long as the document, so properties a script adds stay.
The global object is the `Window`.

### The DOM for scripts

- **Changing the tree:** the DOM spec's insert, remove, replace and
  pre-insertion checks, behind `appendChild`, `insertBefore`,
  `removeChild`, `replaceChild`, `append`, `prepend`, `before`,
  `after`, `remove` and `replaceChildren`; `textContent`; `innerHTML`,
  set with the HTML spec's fragment parsing algorithm and read with
  its serialisation algorithm; `createElement`, `createTextNode` and
  `createDocumentFragment`.
- **Finding nodes:** `getElementById`, `querySelector` and
  `querySelectorAll` (stage 3's selectors), `getElementsByTagName` and
  `getElementsByClassName`, `children`, `childNodes`, and the
  parent, sibling and child accessors.
- **Attributes:** `getAttribute`, `setAttribute`, `removeAttribute`,
  `hasAttribute`, `toggleAttribute`, `id`, `className`, `classList`
  (a DOMTokenList), `dataset`, and the HTML elements' reflected
  attributes (`href`, `type`, `name`, `hidden` and the rest).
- **Forms:** `value`, `checked`, `defaultValue`, `disabled`,
  `required`, `form`, `elements` (with each field also a named
  property of its form, as `form.term`), `requestSubmit()`, `submit()`,
  `reset()`, `checkValidity()`, `reportValidity()`,
  `setCustomValidity()` (the customError state stage 6 left out),
  `validity` and `validationMessage`; `select.value`, `options` and
  `selectedIndex`. Changing a control's attributes or children from a
  script runs the spec's steps for it: a new `type` rebuilds its shadow
  tree, and `value` and `checked` attributes count until the dirty
  flags are set.
- **Events:** `addEventListener` (with `capture`, `once` and
  `passive`), `removeEventListener` and `dispatchEvent`; the DOM spec's
  dispatch, through capture, target and bubble phases, with
  `stopPropagation`, `stopImmediatePropagation` and `preventDefault`;
  `onclick`-style event handler attributes and properties; `Event`,
  `MouseEvent`, `KeyboardEvent`, `FocusEvent`, `InputEvent` and
  `SubmitEvent`, with their constructors.
- **What the browser fires:** a click fires `mousedown`, `mouseup`
  and `click`, and the activation behaviour stage 6 runs happens only
  if `click` isn't cancelled, with a checkbox's and radio's change
  undone if it is (the spec's legacy-pre-activation and
  legacy-canceled-activation behaviours); typing fires `keydown`,
  `beforeinput`, `input` and `keyup`; leaving a changed field fires
  `change`; checkboxes, radios and selects fire `input` and `change`;
  focus fires `blur`, `focusout`, `focus` and `focusin`; submitting
  fires `submit` (cancellable, with its `submitter`) and `formdata`;
  invalid controls fire `invalid`; resetting fires `reset`.

### The browser's objects

- `window` and `self`, `document`, `console` (`log`, `info`, `warn`,
  `error`, `debug`, written to the terminal as Chrome's console shows
  them), `setTimeout`, `setInterval`, `clearTimeout`,
  `clearInterval`, `queueMicrotask`, `atob` and `btoa`, and
  `crypto.randomUUID()`.
- `location`: its parts as getters, its setters, `assign`, `replace`
  and `reload`, each navigating; changing only the fragment doesn't
  reload.
- `history`: `length`, `state`, `back()`, `pushState` and
  `replaceState`, which change the URL and history without loading;
  going back to such an entry fires `popstate`.
- `URL` and `URLSearchParams`, on stage 1's URL parser, as the URL
  spec defines them; `URLSearchParams` takes a string, a record or a
  sequence of pairs, and serialises with the
  `application/x-www-form-urlencoded` serialiser stage 6 wrote.
- `fetch()`, with `Headers` and `Response` (`ok`, `status`,
  `statusText`, `headers`, `url`, `text()` and `json()`): it takes a
  URL and an init dictionary (`method`, `headers`, `body` as a string),
  runs the request as a task, and resolves with the response. There
  are no origin checks yet: a page can read any reply until stage 8
  adds CORS. `localStorage` comes in stage 8 too.

### Errors

An uncaught exception, in a script, a listener or a timer, is written
to the terminal as Chrome's console shows it: `Uncaught TypeError: x
is not a function`, then the script's URL and line. The page goes on.

### Where tinybrowser does less

- Strict mode only; no `with`, `eval`'s direct form runs as indirect,
  and no `Function` constructor from strings.
- No `Proxy`, `Reflect`, typed arrays, `ArrayBuffer`, `BigInt`,
  `WeakRef`, `Intl` or `Atomics`; `toLocaleString` is `toString`.
- Regular expressions have no `\p{…}` property escapes and no `v`
  flag.
- Without the `u` flag, `i` matches by Unicode's simple case folding,
  as it does with `u`, rather than by upper-casing: a few characters,
  such as `ſ` and the Kelvin sign, match `s` and `k` where Chrome's
  don't.
- A module with top-level `await` runs as an async function, and the
  modules that import it wait for it to finish.
- No `document.write`, workers, `element.style`, `getComputedStyle`
  or `MutationObserver`.
- A request blocks the page's scripts while it waits; from stage 10
  it no longer blocks the window.
- Scripts are decoded as UTF-8 whatever their `charset`.
- `WeakMap` and `WeakSet` hold their keys strongly; `normalize()`
  returns the string unchanged; `localeCompare` compares code units;
  `toLowerCase` and `toUpperCase` map one character at a time, without
  Unicode's special casings.
- Setting a part of `location` builds the new URL's text and parses
  it, rather than running the URL parser from that part's state.
- A history entry's state lives with its document: going back to an
  entry whose document is loaded again gives `history.state` null.
- No `mousemove`, `mouseover`, `keypress`, `pagehide` or `unload`;
  `screenX` and `screenY` are the same as `clientX` and `clientY`.

## Stage 8: origins

### What it adds

Fetch's rules for what a page may read from other origins, which stage
7's `fetch` ignored, and Web Storage's `localStorage` and
`sessionStorage`.

### Requests

Every request goes through `net/fetch.cpp`, WHATWG Fetch's "main
fetch", in front of stage 1's HTTP client, which now sends one request
and no longer follows redirects itself. A request carries, as Fetch's
does:

- **Its origin:** the page's that asks for it, or none for what the
  user asks for, such as the URL tinybrowser starts on.
- **Its mode:** `navigate` for a document; `no-cors` for a style sheet
  or a classic script; `cors` for `fetch()`, a module script, and a
  classic script with a `crossorigin` attribute; and `fetch()`'s
  `mode` option can ask for `same-origin` or `no-cors`.
- **Its credentials mode:** `omit`, `same-origin` or `include`, from
  `fetch()`'s `credentials` option or a script's `crossorigin`
  (`use-credentials` is `include`, any other value `same-origin`); a
  module's imports are fetched with its credentials mode.
  tinybrowser has no cookies yet, so nothing more is sent; the mode
  only changes what the CORS check accepts.

Main fetch then decides, at each URL the request goes to:

- The same origin as the request's, and nothing cross-origin before
  it, or a navigation: fetched as it is ("basic").
- `same-origin` mode: blocked.
- `no-cors` mode: fetched, but the page gets an opaque reply: status
  0, no headers and an empty body. A style sheet or classic script
  still uses what's inside it, as Chrome does.
- `cors` mode: fetched with a preflight first if it needs one, and the
  reply checked (below). Once a request has gone cross-origin, it
  stays a CORS request after any redirect back.

The `Origin` header is sent, as Fetch's "append a request `Origin`
header" says, with every CORS request and every request whose method
isn't `GET` or `HEAD`; it's `null` once a redirect has gone to another
origin and away again.

### The CORS check

A reply to a CORS request must have `Access-Control-Allow-Origin` set
to the request's origin, or to `*` unless the credentials mode is
`include`; with `include`, it must also have
`Access-Control-Allow-Credentials: true`.

A page then sees only the CORS-safelisted response headers
(`Cache-Control`, `Content-Language`, `Content-Length`, `Content-Type`,
`Expires`, `Last-Modified`, `Pragma`) and those named in
`Access-Control-Expose-Headers` (`*` naming all of them, unless the
credentials mode is `include`). No reply shows `Set-Cookie`.

### Preflights

A CORS request from `fetch()` needs a preflight when its method isn't
`GET`, `HEAD` or `POST`, or it has a header that isn't
CORS-safelisted: anything but `Accept`, `Accept-Language`,
`Content-Language`, `Content-Type` (only
`application/x-www-form-urlencoded`, `multipart/form-data` or
`text/plain`) and `Range`, each with a value of at most 128 bytes and
Fetch's allowed characters, and at most 1,024 bytes of them together.

The preflight is an `OPTIONS` request with `Accept: */*`,
`Access-Control-Request-Method`, and `Access-Control-Request-Headers`
listing the unsafe header names, lowercased and sorted. Its reply must
pass the CORS check, have an ok status (a redirect fails), and allow
the method in `Access-Control-Allow-Methods` and each unsafe header in
`Access-Control-Allow-Headers` (`*` allowing any, except
`Authorization` and except with credentials `include`).

What a preflight allows is cached, as Fetch's CORS-preflight cache:
per origin, URL and credentials, for `Access-Control-Max-Age` seconds,
5 if it's missing, and at most 2 hours, as Chrome caps it. A request
whose method and headers the cache allows skips the preflight; a
failed request clears that URL's entries.

### Redirects

Followed, up to 20, as before, with Fetch's rules: a redirect to a URL
with a username or password fails a CORS request; `Authorization` is
dropped once a redirect goes to another origin; the CORS check runs on
every redirect's reply too; and a preflight runs again for the new
URL if it needs one.

### What scripts can set

`fetch()`'s headers follow Fetch's `Headers` guards: a script can't set
the forbidden request headers (such as `Host`, `Origin`, `Cookie`,
`Content-Length`, and any `Proxy-` or `Sec-` header), which are left
out without an error; in `no-cors` mode only the no-CORS-safelisted
headers are kept, and the method must be `GET`, `HEAD` or `POST`. A
reply's `Headers` can't be changed. `CONNECT`, `TRACE` and `TRACK`
aren't allowed.

### When a request is blocked

As Chrome: the message is written to the terminal, such as `Access to
fetch at 'http://localhost:8000/x' from origin 'http://localhost:8080'
has been blocked by CORS policy: No 'Access-Control-Allow-Origin'
header is present on the requested resource.`, with Chrome's wording
for each failure, and `fetch()` rejects with `TypeError: Failed to
fetch`. A blocked script isn't run, and an `error` event is fired at
its element.

### Storage

`localStorage` and `sessionStorage`, as Web Storage's `Storage`
interface: `length`, `key()`, `getItem()`, `setItem()`,
`removeItem()`, `clear()`, and each item as a property
(`localStorage.token`). Keys are kept in sorted order.

- **`localStorage`:** one area per origin, shared by all its pages,
  kept on disk in `~/Library/Application Support/tinybrowser/Local
  Storage/`, one file per origin (`http_localhost_8080.localstorage`),
  written each time it changes. The file holds each key and value as
  a length and UTF-16 code units, so any string survives.
- **`sessionStorage`:** one area per origin for the window, kept while
  it's open, across its pages.
- **Quota:** as Chrome's: 10 MiB per area, counting each code unit of
  each key and value as 2 bytes. A `setItem` that would go over, and
  makes the item bigger, throws `QuotaExceededError` ("Setting the
  value of 'x' exceeded the quota.").
- A page with an opaque origin gets `SecurityError` ("Access is denied
  for this document.").

### Where tinybrowser does less

- No cookies, so `credentials` changes only the checks.
- The `storage` event, which fires in other windows of the same
  origin, never fires: there's one window.
- No `redirect` option for `fetch()`: redirects are always followed.
- Errors in a cross-origin classic script aren't muted to "Script
  error.": tinybrowser fires no `error` event at the window for a
  script's errors, so there's nothing for the page to see.

## Stage 9: bytecode

### What changes

The tree-walking interpreter goes. Each function is compiled to
bytecode the first time it's called, and an interpreter runs the
bytecode, as V8's Ignition does: the parser and the abstract syntax
tree stay as they are, and so do the objects, the library and the
host. Generators and `async` functions pause by keeping their frame
in the heap, so the coroutine threads and the conservative stack
scanning go.

```
source ─► parser ─► tree ─► scope analysis ─► bytecode generator ─► bytecode ─► interpreter
                                 (once per script)     (once per function, on its first call)
```

### Scope analysis

When a script or module is compiled, one pass over the whole tree finds
every scope (function, block, `catch`, `for` with `let`, `switch`,
class) and what each declares, and resolves each name to its
declaration. As every script is strict, with no `with` and no direct
`eval`, every name resolves before the code runs. A variable then
lives, as V8 decides:

- **In a register,** if no inner function uses it.
- **In a context slot,** if an inner function does. A context is a
  small heap object holding one scope's captured variables and a link
  to the context outside it; a function made by a closure keeps the
  context it was made in.
- **By name, as now:** a script's top-level `var`, function and
  `let`/`const`/`class` (the global object and the global lexical
  declarations), and a module's top-level declarations and imports
  (its module environment, which imports read through).

`this`, `new.target` and the function itself are variables of each
non-arrow function, so an arrow function that uses them captures them
like any other. A named function expression's name is the function
itself. Private names (`#x`) are variables of their class's scope,
each holding the name's private symbol.

`let`, `const` and `class` bindings start as "the hole", a value
scripts never see, and a read checks for it (`Cannot access 'x' before
initialization`), except where the compiler knows the binding is
already set: a later read in the same function and scope, outside a
`switch`. A derived constructor's `this` is the hole until `super()`.

### The frame

Each call has a frame: the bytecode, the program counter, the
accumulator, and a register file, laid out as `<this>`,
`<closure>`, `<new.target>`, `<context>`, the parameters (`a0`,
`a1`, …), then locals and temporaries (`r0`, `r1`, …). Calls between
script functions go through C++, as calls into the library do, and
the stack check guards both.

### Bytecode

As Ignition's: a byte stream, each instruction an opcode and its
operands, most of them registers, with the accumulator as an
implicit input and output. `a + b * 2` becomes:

```
Ldar a1        ; acc = b
MulSmi [2]     ; acc = acc * 2
Add a0         ; acc = a + acc
```

- **Operands** are one byte; a `Wide` or `ExtraWide` prefix makes the
  next instruction's operands two or four bytes. `Star0` to `Star15`
  store to the first sixteen registers in one byte.
- **Constants** (numbers that aren't small integers, strings, inner
  functions, templates, classes) are in each function's constant pool.
- **Jumps** are relative; a forward jump whose offset doesn't fit its
  operand reads it from the constant pool instead (`JumpConstant`,
  `JumpIfFalseConstant`, …).
- **Peephole optimisation** as the generator emits: a load of the
  register just stored (`Star r0; Ldar r0`), a store of the register
  just loaded, and a load the next instruction overwrites, are left
  out; so is code after a return, throw or jump that no label or
  handler reaches. As V8 does, an operand that's a variable already in
  a register is used where it is, when nothing on the other side can
  change it (`Add a0`, not `Ldar a0; Star r0; …; Add r0`).
- The opcodes are Ignition's where tinybrowser has the same operation
  (`Lda*`, `Sta*`, `Star`, `Mov`, `Get/SetNamedProperty`,
  `CallProperty`, `Construct`, `TestEqualStrict`, `JumpIfToBooleanFalse`,
  `CreateClosure`, `PushContext`, `SuspendGenerator`, `Throw`,
  `Return`, …), and `CallRuntime` reaches the rarer operations, such as
  defining a class, as Ignition's does.

### Control flow

- **Exceptions:** each function has a handler table, as V8's: a range
  of bytecode, where its handler starts, and the register holding the
  context to restore. A `throw` jumps to the innermost handler in the
  same frame, without C++ exceptions; a C++ exception is used only
  when an error leaves the frame, or comes back from the library.
- **`finally`:** as V8's generator compiles it: a break, continue,
  return or throw out of a `try` block stores a token and a value and
  jumps into the `finally` block, which then dispatches on the token
  (`SwitchOnSmiNoFeedback`). A generator's `return()` takes the same
  path.
- **Iteration:** `for-of`, spread and array destructuring call the
  iterator from bytecode, and close it in a `finally`, as the spec
  says.

### Generators and async functions

- A generator's frame lives in its generator object. `SuspendGenerator`
  saves the program counter and returns to whoever resumed it;
  resuming carries on at the `ResumeGenerator` after it, with how it
  was resumed (next, throw or return) for the bytecode to act on.
- `await` suspends the same way; the promise's reaction resumes the
  frame as a job.
- `yield*` is a loop in bytecode, as V8 compiles it.
- A module with top-level `await` is evaluated as an async function;
  the modules after it in the graph wait for it.

### Seeing it

`tinybrowser --print-bytecode URL` prints each function's bytecode as
it's compiled, in V8's `--print-bytecode` format: the function's
name, its parameter and register counts, each instruction with its
offset, bytes and operands, the constant pool and the handler table.

### Where tinybrowser does less than Ignition

- No feedback vectors or inline caches: those need hidden classes,
  which tinybrowser's objects don't have.
- Dispatch is a `switch`, where Ignition's handlers are machine code
  that TurboFan generates.
- No tiering up: there's no compiler past the bytecode.
- Each function is compiled when first called, but the whole script is
  still parsed at once, where V8 preparses inner functions.

## Stage 10: processes

### What changes

tinybrowser becomes two kinds of process, as Chrome is: one browser
process, and a renderer process for the page. A renderer has no network
and no window; it can't open files or sockets, as a sandbox stops it, so
a page that takes over its renderer still can't reach anything the
browser doesn't hand it.

```
                browser process                          renderer process
  window ─ input ─────────────────────────────────────► hit testing, events, scripts
  window ◄─ draw ◄──────────── display list ◄────────── style, layout, paint
  history, navigation ─ network thread ─ body ─────────► parse, build the DOM
  network thread ◄─── Fetch ◄────────────────────────── scripts, style sheets, fetch()
  localStorage, sessionStorage, clipboard, dialogs ◄──── the page's objects
```

It's one binary. `tinybrowser URL` is the browser process; it starts
each renderer as `tinybrowser --type=renderer`, with `posix_spawn` and
one end of a `socketpair` as file descriptor 3. `--print-bytecode` is
passed on, as the engine is in the renderer. A renderer's console
output goes to the same terminal.

The code splits the same way:

```
browser/    the browser process: navigation, history, renderers and
            their sites, the network thread, storage
renderer/   the renderer process: the page (stage 9's Browser class,
            less what moved), and its sandbox profile
ipc/        the messages between them: the interface file, its
            generator and the channel
```

`platform/` is shared: the browser uses the window and drawing, the
renderer measures text with CoreText, which Chrome's renderer sandbox
allows (`allow-font-access` in `renderer.sb`).

### Sites

Each renderer is locked to one site, from before it's given any content
until it exits, as Chrome's site-per-process is. A URL's site is its
scheme and registrable domain, with no port, as Chrome's
`SiteInfo::GetSiteForOrigin` makes it: `http://shop.example.co.uk:8080/a`
is `http://example.co.uk`.

- **The registrable domain** is from the Public Suffix List, its
  private section included, as Chrome's `INCLUDE_PRIVATE_REGISTRIES`.
  The prevailing rule for a host is an exception rule (`!`) if one
  matches, with its leftmost label removed; else the matching rule with
  the most labels, a wildcard (`*`) matching any one label; else `*`.
  The public suffix is the host's labels that rule matches, and the
  registrable domain is one more label.
- **A host with no registrable domain** is its own site: an IP address,
  `localhost`, or a public suffix. So all of `http://localhost`'s ports
  are one site, `http://localhost`.
- **The list** is `net/public_suffixes.inc`, written by
  `net/make_public_suffixes.py` from `public_suffix_list.dat`
  (https://publicsuffix.org/list/), as `html/entities.inc` is: one rule
  per line, internationalised labels in Punycode (`xn--`), as hosts
  are after the URL parser.

### Choosing a renderer

When a navigation's reply arrives, the browser picks a renderer for the
site of the reply's URL, after redirects:

- The current renderer, if it's locked to that site.
- Otherwise a new one, locked to it; the old one is told nothing and
  its channel closed, and it exits when it reads the end of it.
- An error page (a page that didn't load) goes in a renderer locked to
  no site, as Chrome keeps error pages in an error-page process: a
  request or storage call from it is a bad message.

There's one renderer at a time, as there's one window. Going back to a
same-document history entry needs no navigation, so it stays in its
renderer.

### Messages

Messages are typed calls on interfaces, as Mojo's are, declared in
`ipc/page.mojom`, a cut-down Mojom, and written into C++ by
`ipc/generate.py`, as Mojo's bindings are generated from `.mojom` files:

- **Interfaces:** `Renderer`, which the renderer implements and the
  browser calls, and `RendererHost`, the other way.
- **Methods** take arguments and may have a reply (`=> (bool ok)`). A
  reply comes back as a callback, or, for a method marked `[Sync]`,
  the call waits for it. Only the renderer makes sync calls, so a
  renderer that hangs can't hang the browser.
- **Types:** `bool`, `int32`, `uint8`, `uint16`, `double`, `string`
  (UTF-8), `string16`, `string32`, `array<T>`, `T?`, `T[N]`, enums and
  structs mapped onto the C++ ones (`[Cpp=net::Request]`), and
  variants mapped onto `std::variant`, such as the display list's
  commands. A `Url` crosses as its serialisation and is parsed again,
  as Chrome's `url.mojom.Url` is.
- **The channel** carries each message as its length, its method,
  a request id for a reply, and its arguments. Both ends write without
  blocking, keeping what didn't fit for when the socket can take it,
  so neither waits on the other with a full socket. While a sync call
  waits, other messages that arrive are kept and handled, in order,
  once it returns.
- **A bad message:** something a renderer mustn't ask for, such as
  another site's storage, ends it, as Chrome's `ReportBadMessage`
  does, and the window shows the crash page.

`Renderer`:

| Method | What it does |
|---|---|
| `CommitNavigation(url, content_type, body, …)` | Loads a document from a reply's body, as Chrome's `CommitNavigation` |
| `CommitFailedNavigation(url, message)` | Loads the error page |
| `TraverseSameDocument(url, state_id)` | Back or forward within the document: its URL, `popstate` and `hashchange` |
| `Resize(width, height)` | The window's size |
| `Scrolled(y)` | The window scrolled |
| Mouse, wheel, key, text and command methods | Stage 6's input, as `platform::Page` takes it; the wheel and key events reply whether the page took them |

`RendererHost`:

| Method | What it does |
|---|---|
| `Frame(list, fonts, height, new_document)` | The page painted: its display list and the fonts it uses |
| `SetTitle`, `ScrollTo`, `ScrollIntoView` | The window |
| `Navigate(request, replace)` | A link, a form, `location` |
| `[Sync] AddHistoryEntry`, `HistoryGo`, `[Sync] HistoryLength` | `pushState` and `replaceState`, which get the entry's state id back; `history.go()`; `history.length` |
| `[Sync] Fetch(request)` | A script, style sheet or `fetch()`, through the network thread |
| `[Sync] RunModalAlertDialog`, `[Sync] RunModalConfirmDialog` | `alert` and `confirm`, sync as Chrome's are; the browser titles them with the page's origin |
| `[Sync] ClipboardText`, `SetClipboardText` | Copy and paste |
| `[Sync] StorageGetAll`, `StoragePut`, `StorageDelete`, `StorageClear` | `localStorage` and `sessionStorage` |

### Navigation

As Chrome's: the browser fetches the page, then commits it to a
renderer.

1. A navigation comes from the window (the first URL, Back, Reload) or
   from the renderer (`Navigate`, `HistoryGo`). The latest one asked
   for wins; a reply to an older one is dropped.
2. The browser's network thread fetches it, so the window stays live
   while it waits.
3. On the reply, the browser chooses a renderer, adds or replaces the
   history entry, and sends `CommitNavigation` with the whole body. An
   error sends `CommitFailedNavigation` to the error-page renderer.
4. The renderer parses and runs the page, and sends a `Frame` with
   `new_document` set, at which the window scrolls to the top.

History entries live in the browser: each entry's request, its
document's id, and its state's id. Going back to an entry with the
current document sends `TraverseSameDocument`; otherwise it's a
navigation, with stage 6's form resubmission dialog for a `POST`.
**Reload** (⌘R, in the Go menu) navigates to the current entry again,
with the same dialog for a `POST`.

### Frames and input

- The renderer lays out and paints as before, then sends the display
  list in a `Frame`. A `FontId` is the renderer's, so the frame carries
  each new font's family list, size, weight and style once; the
  browser finds its own font for each and maps the ids.
- The window keeps the last frame and draws it, scrolled. It owns the
  scroll position and sends `Scrolled` on each change; the renderer
  keeps a copy for `scrollY` and events' coordinates, and asks for
  scrolling with `ScrollTo` and `ScrollIntoView`.
- Input goes to the renderer as messages, in order, with page
  coordinates. A key event's reply says whether the page cancelled it;
  if not, the window then gives the key to Cocoa's text input, which
  sends the text or command on. A wheel event's reply says whether the
  page scrolled something with it, such as a textarea; if not, the
  window scrolls.
- The caret blinks on a timer in the renderer, which sends a frame each
  time.

### Requests from the page

The renderer's requests (scripts, style sheets, `fetch()`) go to the
browser as sync `Fetch` calls, and the browser runs them through Fetch
on its network thread, so CORS is checked in the browser, as Chrome's
network service checks it. A request's origin must be of the
renderer's site; one that isn't is a bad message.

### Storage

The browser keeps every storage area, and renderers use them as
Chrome's `StorageArea` interface does:

- A renderer reads an origin's whole area with a sync `StorageGetAll`
  the first time a page uses it, keeps a copy, and sends each change
  without waiting for a reply.
- The quota is checked in both: in the renderer, to answer `setItem`
  at once, and in the browser, which doesn't trust it, as Chrome's
  10 MiB quota is "enforced in renderer processes and the browser
  process".
- An origin not of the renderer's site is a bad message.

### The sandbox

The renderer applies `renderer/renderer.sb`, built into the binary, with
`sandbox_init` before it reads its first message. As Chrome's
`renderer.sb` and `common.sb`, it denies everything by default
(`deny default`), then allows only reading the system's libraries and
fonts, and the font services CoreText asks (`com.apple.fonts`,
`com.apple.FontObjectsServer`). So no network, no files to write, and
no window server. File descriptors already open, such as its socket and
the terminal, still work, as Chrome's sandbox README says. Chrome's
browser compiles the profile and sends it to the child; tinybrowser's
renderer applies its own.

### When a renderer crashes

The browser notices the channel close or the process end when it
didn't close it, and draws a crash page itself in place of the page:
"This page crashed", and "Reload with ⌘R". Reload, Back or a new
navigation starts a new renderer, as Chrome's sad tab's reload does.
Its wording is tinybrowser's own.

### Where tinybrowser does less than Chrome

- One renderer at a time: no spare renderer started ahead, no process
  limit or reuse, and no iframes, so no out-of-process frames.
- The body is sent whole in `CommitNavigation`, where Chrome streams it
  through a data pipe as it arrives.
- No compositor or GPU process: the renderer sends its display list and
  the browser draws it, where Chrome's renderer sends compositor frames
  to the GPU process.
- The network runs on a thread in the browser, where Chrome's network
  service is a process of its own.
- No `beforeunload` or `unload`.
- `sandbox_init` with a profile string is the deprecated public form of
  what Chrome calls through its own Seatbelt wrapper.

## Stage 11: the URL box

### What it adds

A toolbar above the page with one text field: the URL box, the browser
process's, as Chrome's omnibox is. It's a Cocoa `NSTextField`, in
`platform/window.mm`; the page's view sits below it.

### What it shows

The current entry's URL in full, as serialised
(`http://localhost:8080/?term=lamp`). The browser sets it when a
navigation commits (the reply's URL, after redirects, or the failed
request's), when `pushState` or `replaceState` adds or changes an entry,
and on going back within a document. While the box has focus and its
text has been edited, a new URL doesn't replace the typed text, as
Chrome's `ResetDisplayTexts` keeps a draft; it's shown once the edit
ends.

### Typing a URL

- **⌘L** (File ▸ Open Location) focuses the box and selects its text,
  as Chrome's omnibox selects all when the user focuses it.
- **Enter** fixes the text up and navigates: a new history entry,
  asked for by the browser, so the request has no origin, as the first
  URL has none. The page's view then takes focus.
- **Escape** puts the current URL back and gives the page focus.

Fixing up follows Chrome's `url_fixer.cc`:

- Leading and trailing whitespace goes.
- The text before the first `:` is a scheme, unless it has a `.` in it
  (`www.example.com:/`), or the `:` is followed by a port, digits up to
  65535 then the end or `/`, `?` or `#` (`localhost:8080/a`). With no
  scheme, it's `http://` and the text.
- The result goes through the URL parser. If it fails, as text with a
  space in its host does, the box turns red and nothing navigates;
  Chrome would search instead, but its search engines need `https:`.

### Where tinybrowser does less than Chrome

- No suggestions, no search, and no elided form (`http://` and the
  trailing `/` are always shown).
- A typed URL that differs from the current one only by its fragment
  loads the page again, where Chrome scrolls within it.
