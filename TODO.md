# TODO

How it works is in [DESIGN.md](DESIGN.md), by part; its "Stages" table
lists these stages, which are also `../TODO.md`'s step 6.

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
  forms/      the form elements, their state, validation and
              submitting
  editing/    typing in a text control: selection and commands
  layout/     the fragment tree
  paint/      the display list
  js/         the engine, which uses nothing else here
  bindings/   the DOM's objects for the engine, and the event loop
```

## Stage 1: fetch and show text

Described in `DESIGN.md`'s [URLs](DESIGN.md#urls), [The
network](DESIGN.md#the-network) and [Decoding and HTML
parsing](DESIGN.md#decoding-and-html-parsing):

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

Described in `DESIGN.md`'s [The DOM](DESIGN.md#the-dom), [Decoding and
HTML parsing](DESIGN.md#decoding-and-html-parsing),
[Layout](DESIGN.md#layout), [Paint and the
window](DESIGN.md#paint-and-the-window) and [Navigation and
history](DESIGN.md#navigation-and-history):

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

Described in `DESIGN.md`'s [CSS](DESIGN.md#css),
[Layout](DESIGN.md#layout) and [Paint and the
window](DESIGN.md#paint-and-the-window); built in three parts, each
tried by hand and committed.
Parts 1 and 2 were built together, as both rewrite layout:

- [x] Design it in `DESIGN.md`, after reading the specs for it

Part 1, from CSS text to computed styles:

- [x] The tokeniser and parser, in `css/tokeniser.cpp` and
      `css/parser.cpp`
- [x] Selectors: parsing, matching and specificity, in
      `css/selectors.cpp`
- [x] Values and properties: lengths, colours, keywords, shorthands,
      initial values and inheritance, in `css/properties.cpp`
- [x] The default style sheet, `css/html.css`, built into the binary
- [x] Presentational hints, in `css/hints.cpp`
- [x] `<style>`, `<link rel=stylesheet>` and `style` attributes
- [x] The cascade, computed values and `var()`, in `css/cascade.cpp`
- [x] Fonts from `font-family`, weight, style and size, in `platform/`
- [x] Layout and paint using computed `display`, fonts, colours,
      `white-space` and `text-decoration`, in place of stage 2's
      table
- [x] Try it by hand

Part 2, the box model:

- [x] Block widths and heights, `min-`/`max-`, `box-sizing`, and
      margin collapsing
- [x] Inline boxes' margins, borders, padding and backgrounds, and line
      heights from every inline box
- [x] `inline-block`, `text-align` and list markers
- [x] Backgrounds, borders, `border-radius` and `opacity` in paint
- [x] Try it by hand

Part 3, flexbox:

- [x] Flex items, `order`, and the flex layout algorithm, in
      `layout/flex.cpp`
- [x] Try it by hand: the shop's three pages against Chrome

## Stage 4: grid

Described in `DESIGN.md`'s [Grid](DESIGN.md#grid):

- [x] Design it in `DESIGN.md`, after reading the spec for it
- [x] The grid properties and shorthands, in `css/properties.cpp`
- [x] Grid items in the box tree
- [x] Placement, with areas, named lines and auto-placement, in
      `layout/grid.cpp`
- [x] The track sizing algorithm
- [x] Item alignment, baselines and content alignment, and the
      container's sizes and baseline
- [x] Try it by hand: the shop's three pages against Chrome

## Stage 5: tables

Described in `DESIGN.md`'s [Tables](DESIGN.md#tables):

- [x] Design it in `DESIGN.md`, after reading the specs for it
- [x] The table properties, `vertical-align` for cells, the default
      style sheet's table rules, and the table presentational hints
- [x] Table boxes and fixup, with the table wrapper box
- [x] The grid, from the HTML forming-a-table algorithm, track merging
      and missing cells, in `layout/table.cpp`
- [x] Column measures and width distribution, auto and fixed
- [x] Row heights, spanning cells, height distribution, cell
      alignment, captions and positions
- [x] Separated and collapsed borders
- [x] Painting: the table's area and the cell background layers
- [x] Try it by hand: tables with spans, captions, both border models,
      fixed layout, percentages and `vertical-align`, against Chrome

## Stage 6: forms

Described in `DESIGN.md`'s [Forms and
editing](DESIGN.md#forms-and-editing):

- [x] Design it in `DESIGN.md`, after reading the specs for it
- [x] Shadow roots in `dom/`, and the form elements' classes and state
      in `forms/`, created by the tree builder
- [x] Shadow trees in the cascade, `::placeholder`, the new
      pseudo-classes, and `outline`, `overflow` and
      `-webkit-text-security`
- [x] Chrome's control rules in `css/html.css`
- [x] Boxes from the flat tree, the controls' sizes, and clipping
- [x] Painting checkboxes, radios, the select arrow, outlines, the
      caret and selection
- [x] Focus, Tab order and `autofocus`
- [x] Hit testing and activation, in place of `link_at`
- [x] Typing, in `editing/`, through Cocoa's text input, with the
      clipboard
- [x] The select drop-down
- [x] Validation and its bubble
- [x] Submitting and resetting, with requests that have a method and
      body, and POST in history
- [x] Try it by hand: the shop's login, sell and search forms; a page
      of every control; GET and POST forms against a test server

## Stage 7: JavaScript

Described in `DESIGN.md`'s [The JavaScript
engine](DESIGN.md#the-javascript-engine) and [Scripts in a
page](DESIGN.md#scripts-in-a-page):

- [x] Design it in `DESIGN.md`, after reading the specs for it
- [x] The tokeniser and parser, in `js/`
- [x] Values, objects, the heap and its collector
- [x] The tree-walking interpreter
- [x] The library: the built-in objects
- [x] Generators, promises and `async`/`await`, on coroutine threads
- [x] Regular expressions, with `js/make_case_folding.py` and the
      table it writes
- [x] Modules
- [x] The IDL files and `bindings/generate.py`
- [x] Changing the DOM, with the form controls' steps
- [x] Scripts in the page, and the event loop
- [x] Events, and the ones the browser fires
- [x] `location`, `history`, `URL`, `URLSearchParams`, `fetch`,
      timers, `console`, `atob` and `btoa`, and `crypto.randomUUID()`
- [x] Try it by hand: the shop's search, with the gateway running; a
      page of scripts exercising the language and the DOM

## Stage 8: origins

Described in `DESIGN.md`'s [The network](DESIGN.md#the-network) and
[Storage](DESIGN.md#storage):

- [x] Design it in `DESIGN.md`, after reading the specs for it
- [x] Main fetch, in `net/fetch.cpp`: modes, credentials, the `Origin`
      header and redirects; stage 1's client sending one request
- [x] The CORS check, preflights and the preflight cache, with Chrome's
      messages
- [x] Each request's mode: navigations, style sheets, classic and
      module scripts, and `fetch()`'s `mode` and `credentials`
- [x] `fetch()`'s header guards and filtered replies
- [x] `localStorage` and `sessionStorage`
- [x] Try it by hand: the shop with its gateway, and a page fetching
      across origins with and without CORS

## Stage 9: bytecode

Described in `DESIGN.md`'s [The JavaScript
engine](DESIGN.md#the-javascript-engine):

- [x] Design it in `DESIGN.md`, after reading V8's docs on Ignition
- [x] The bytecode format: opcodes, operand widths, the constant pool,
      handler and source position tables, and the disassembler
- [x] Scope analysis: registers, context slots and names
- [x] The bytecode generator, with peephole optimisation and lazy
      compilation
- [x] The interpreter, in place of the tree-walking one
- [x] Generators, `async` functions and top-level `await` on suspended
      frames; the coroutine threads removed
- [x] `--print-bytecode`
- [x] Try it by hand: stage 7's scripts and pages, the shop, and
      timings before and after

## Stage 10: processes

Described in `DESIGN.md`'s [Processes and
IPC](DESIGN.md#processes-and-ipc), [Navigation and
history](DESIGN.md#navigation-and-history) and
[Storage](DESIGN.md#storage):

- [x] Design it in `DESIGN.md`, after reading Chromium's docs on its
      process model
- [x] `net/make_public_suffixes.py`, the `net/public_suffixes.inc` it
      writes, and sites, in `browser/site.cpp`
- [x] `ipc/page.mojom`, `ipc/generate.py` and the channel, in
      `ipc/channel.cpp`
- [x] The renderer process, in `renderer/`: stage 9's page, talking to
      the browser through `RendererHost`
- [x] The browser process, in `browser/`: launching renderers, choosing
      one by site, navigation and history, the network thread, storage,
      and bad messages
- [x] Frames and fonts, input with its replies, and scrolling, in
      `platform/`
- [x] The sandbox, `renderer/renderer.sb`
- [x] The crash page, and Reload
- [x] Try it by hand: the shop with its gateway; a cross-site link and
      back; a slow page with the window still live; killing the
      renderer; a renderer asking for another site's storage

## Stage 11: the URL box

Described in `DESIGN.md`'s [The URL box](DESIGN.md#the-url-box):

- [x] Design it in `DESIGN.md`, after reading Chromium's omnibox and URL
      fixer
- [x] The toolbar and its field, ⌘L, Enter and Escape, in
      `platform/window.mm`
- [x] The URL shown, and typed URLs fixed up and navigated to, in
      `browser/browser.cpp`
- [x] Try it by hand: typing `localhost:8080`, `127.0.0.1:8765/two.html`,
      a full URL and `red lamp`; ⌘L and Escape; the URL after a link,
      `pushState`, Back and a redirect

## Stage 12: Blob, File and images

- [x] Design it in `DESIGN.md`, after reading the File API, Fetch's
      body handling and the HTML spec's images
- [x] `Blob` and `File`: the constructors, `size`, `type`, `name`,
      `lastModified`, `slice()` and `text()`; not the `ArrayBuffer`
      parts, as the engine has none
- [x] Blobs' bytes kept in the browser process, the renderer holding
      an id, as Chrome's blob registry does
- [x] `fetch()` with a `Blob` body, and `Response.blob()`
- [x] `URL.createObjectURL`, `URL.revokeObjectURL`, and the blob URL
      store in the browser process, `blob:` URLs served by its fetch
- [x] `<img>`: fetching, decoding with ImageIO in the renderer, layout
      as a replaced element, and drawing, the decoded pixels sent to
      the browser once per image; an animated GIF's first frame
- [x] `loading="lazy"`: loading once layout puts the image near the
      window
- [x] `aspect-ratio` and `object-fit`
- [x] Try it by hand: every shop page loading, thumbnails, the item
      page and photo previews

## Stage 13: incremental style and layout

- [x] Design it in `DESIGN.md`, after reading Blink's style
      invalidation, style recalc and LayoutNG's layout cache
- [x] Style marked dirty by DOM changes, with Blink's invalidation sets
      for class, id and attribute changes, and only marked subtrees
      restyled
- [x] Custom properties shared between parent and child, as Blink's
      `StyleInheritedVariables`
- [x] The box tree kept between frames, rebuilt only under restyled
      elements
- [x] Boxes marked as needing layout, and each box's last result
      reused when its constraints are the same and nothing inside
      changed
- [x] Box positions relative to their parent, in layout, paint and hit
      testing
- [x] Try it by hand: every shop page, typing in a field, and the
      home page's load time measured against stage 12's

## Stage 14: positioning

- [x] Design it in `DESIGN.md`, after reading CSS Positioned Layout 3,
      CSS 2.1's Appendix E and CSS Values 4's math functions
- [x] `position`: `static`, `relative`, `absolute`, `fixed` and
      `sticky`, with `inset` and its longhands
- [x] `z-index` and stacking contexts, in paint order
- [x] `calc()`, `min()`, `max()` and `clamp()`, for lengths and numbers
- [x] Try it by hand: the shop's toasts, sticky filters and visually
      hidden labels

## Stage 15: dialogs

- [x] Design it in `DESIGN.md`, after reading the HTML spec's `dialog`
      element and the top layer
- [x] `<dialog>`: `open`, `show()`, `showModal()`, `close()` and
      `returnValue`, and the `close` and `cancel` events
- [x] The top layer, `::backdrop`, and the page behind a modal made
      inert
- [x] Escape closing a modal
- [x] Try it by hand: the shop's cart drawer

## Stage 16: web fonts

- [x] Design it in `DESIGN.md`, after reading CSS Fonts 4's
      `@font-face`
- [ ] `@font-face`: `font-family`, `src` with `url()` and `format()`,
      weight ranges and `font-display`
- [ ] Fonts fetched, loaded with CoreText in the renderer, and passed
      to the browser process to draw with
- [ ] Try it by hand: the shop in Source Serif 4 and Fraunces

## Stage 17: media queries and `:has()`

- [x] Design it in `DESIGN.md`, after reading Media Queries 5 and
      Selectors 4's `:has()`
- [ ] `@media`: widths and `prefers-reduced-motion`, styled again when
      the window is resized
- [ ] `:has()`
- [ ] Try it by hand: the shop at narrow and wide sizes, and checkout
      with and without its summary

## Stage 18: the pointer

- [x] Design it in `DESIGN.md`, after reading UI Events, Pointer
      Events and Selectors 4's `:hover` and `:active`
- [ ] Mouse moves from the window to the renderer
- [ ] `mousemove`, `mouseover`, `mouseout`, `mouseenter` and
      `mouseleave`
- [ ] `:hover` and `:active`
- [ ] `cursor` and `pointer-events`
- [ ] Tooltips from `title`
- [ ] Try it by hand: the shop's hover states, cursors and the chart's
      tooltips

## Stage 19: generated content and paint effects

- [x] Design it in `DESIGN.md`, after reading CSS Generated Content 3,
      CSS Lists 3's counters, CSS Backgrounds 3, CSS Images 3, CSS
      Transforms 1 and CSS Masking 1
- [ ] `::before` and `::after`, `content`, counters and `attr()`
- [ ] `box-shadow`
- [ ] 2D `transform`
- [ ] `linear-gradient()` and `repeating-linear-gradient()`, with
      `background-size` and `background-position`
- [ ] `clip-path: inset()`
- [ ] `letter-spacing`, `text-underline-offset` and
      `font-variant-numeric`
- [ ] `accent-color` and `appearance`
- [ ] Try it by hand: the shop's cards, focus rings, skeletons and
      checkout steps

## Stage 20: SVG

- [x] Design it in `DESIGN.md`, after reading SVG 2
- [ ] `<svg>` as a replaced element, with `viewBox` and
      `preserveAspectRatio`
- [ ] `<rect>` and `<line>`, with `fill` and `stroke` from attributes and CSS,
      and `<title>` tooltips
- [ ] Try it by hand: the sales chart on Your listings

## Stage 21: files and drag and drop

- [x] Design it in `DESIGN.md`, after reading the HTML spec's file
      inputs and drag and drop
- [ ] `<input type=file>`: the browser process's file picker, the
      files read there and sent to the renderer, and `FileList`
- [ ] The drag-and-drop model: `draggable`, `dragstart`, `dragover`,
      `dragleave`, `drop` and `dragend`, and `DataTransfer`
- [ ] Files dropped on the window from Finder
- [ ] Try it by hand: adding, dropping and reordering photos on Sell
      and Your listings

## Stage 22: animations, IntersectionObserver and dates

- [x] Design it in `DESIGN.md`, after reading CSS Animations 1, CSS
      Transitions 1, Intersection Observer and ECMA-402's
      `DateTimeFormat`
- [ ] `@keyframes`, `animation` and `transition`, run on frames
- [ ] Animated GIFs, played on the same frames
- [ ] `IntersectionObserver`
- [ ] `Intl.DateTimeFormat` on CoreFoundation's date formatter, and
      `toLocaleDateString`, `toLocaleTimeString` and `toLocaleString`
      calling it, as ECMA-402 says
- [ ] Try it by hand: the shop's shimmer, drawer and toasts; infinite
      scroll on search; dates on orders and reviews
