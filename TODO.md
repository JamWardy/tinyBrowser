# TODO

How it works is in `DESIGN.md`. The stages are the ones there, and in
`../TODO.md`'s step 6.

```
tinybrowser/
  Makefile
  main.cpp    the URL from the command line, loading pages, and
              history
  platform/   the window, input and drawing, on Cocoa, CoreGraphics
              and CoreText; the only Objective-C++
  util/       UTF-8, both ways
  net/        URLs and the HTTP client
  html/       decoding, the tokeniser and tree construction
  dom/        the document's nodes
  css/        parsing, selectors and the cascade
  layout/     the fragment tree
  paint/      the display list
  js/         the engine, which uses nothing else here
  bindings/   the DOM's objects for the engine, and the event loop
```

## Stage 1: fetch and show text

As in `DESIGN.md`:

- [x] Design it in `DESIGN.md`, after reading the specs for it
- [x] The `Makefile`, `compile_flags.txt` and `.gitignore`
- [x] UTF-8 encoding and decoding, in `util/utf8.cpp`
- [x] The URL parser and serialiser, with hosts, in `net/url.cpp`
- [x] The HTTP client and redirects, in `net/http.cpp`
- [x] Decoding and preprocessing the page, in `html/input.cpp`
- [x] The named character references: `html/make_entities.py` and
      the `html/entities.inc` it writes
- [x] The tokeniser, in `html/tokeniser.cpp`
- [x] The page's text, printed, in `main.cpp`
- [x] Try it by hand: the shop's three pages; a `404`; a redirect,
      with and without a fragment; a chunked reply; a port nothing
      listens on; `https:` and `ftp:` URLs; relative and odd URLs
      (`http://LOCALHOST:80/a/./b/../c`, `http://0x7f.1:8080/`,
      `http://[::1]:8080/`); character references (`&amp;`, `&notin;`,
      `&notit;`, `&#x80;`); and a page in another `charset`

## Stage 2: the DOM, layout and drawing

As in `DESIGN.md`:

- [x] Design it in `DESIGN.md`, after reading the specs for it
- [x] The nodes, in `dom/`
- [x] Tree construction, in `html/tree_builder.cpp`, with the
      tokeniser's state switched there and not in `main.cpp`
- [x] Each element's `display`, and the box tree with its anonymous
      blocks, in `layout/`
- [x] Block and inline layout, with whitespace and line wrapping, in
      `layout/`
- [x] The display list, in `paint/`
- [x] The window, drawing and measuring text, in `platform/`, and the
      `Makefile`'s Objective-C++ and frameworks
- [x] Scrolling, following links, going back, and the title
- [x] Try it by hand: the shop's three pages; resizing; scrolling a
      long page; a link and back; a page that won't load; misnested
      tags (`<b><i></b></i>`, `<p><div>`, `<a>` in `<a>`); a table
      with text misplaced in it; `<svg>` with `viewBox`; a `<pre>`;
      `hidden` and `display: none` elements

## Stage 3: CSS

- [ ] Design it in `DESIGN.md`, after reading the specs for it
- [ ] Parsing style sheets
- [ ] Selectors, the cascade, inheritance and custom properties
- [ ] The box model, colours and fonts
- [ ] Flexbox
- [ ] Try it by hand

## Stage 4: grid

- [ ] Design it in `DESIGN.md`, after reading the spec for it
- [ ] Grid layout
- [ ] Try it by hand

## Stage 5: tables

- [ ] Design it in `DESIGN.md`, after reading the spec for it
- [ ] Table layout
- [ ] Try it by hand

## Stage 6: forms

- [ ] Design it in `DESIGN.md`, after reading the specs for it
- [ ] Inputs and buttons, focus and typing
- [ ] Submitting
- [ ] Try it by hand

## Stage 7: JavaScript

- [ ] Design it in `DESIGN.md`, after reading the specs for it
- [ ] The engine's tokeniser and parser
- [ ] The tree-walking interpreter
- [ ] Promises and `async`/`await`
- [ ] Modules
- [ ] Regular expressions
- [ ] The DOM bindings and the event loop
- [ ] `location`, `history`, `URLSearchParams`, `atob` and the rest
      the shop's pages use
- [ ] Try it by hand

## Stage 8: origins

- [ ] Design it in `DESIGN.md`, after reading the specs for it
- [ ] Same-origin rules and CORS, with preflights
- [ ] `localStorage`
- [ ] Try it by hand

## Stage 9: bytecode

- [ ] Design it in `DESIGN.md`, after reading V8's docs on Ignition
- [ ] The bytecode compiler
- [ ] The bytecode interpreter, in place of the tree-walking one
- [ ] Try it by hand

## Stage 10: processes

- [ ] Design it in `DESIGN.md`, after reading Chromium's docs on its
      process model
- [ ] The browser process and the renderer process
- [ ] Try it by hand
