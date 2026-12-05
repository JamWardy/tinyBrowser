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

This file describes tinybrowser as it is now, one section per part.
It was built in stages, listed under "Stages" at the end and in
`TODO.md`.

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
| `Blob`, `File`, blob URLs | W3C File API; WHATWG Fetch's "extract a body" and `blob:` scheme fetch |
| `<img>` | WHATWG HTML, "Images" and "Lazy loading attributes" |
| Sizing replaced elements, `aspect-ratio`, `object-fit` | CSS 2.1 sections 10.3.2, 10.4 and 10.6.2; CSS Box Sizing 4; CSS Images 3 |
| Positioning, stacking and painting order | CSS Positioned Layout 3; CSS 2.1 section 9.9.1, section 11.1.1 and Appendix E; CSS Display 3's blockification; CSS Color 4's `opacity` |
| `calc()`, `min()`, `max()`, `clamp()` | CSS Values 4 section 10 |
| `<dialog>`, the top layer, inertness, Escape | WHATWG HTML 4.11.4, 6.3 and 6.10; CSS Positioned Layout 4 section 3 |
| `min-content`, `max-content`, `fit-content` | CSS Sizing 3 |
| Web fonts | CSS Fonts 4 sections 4 and 5 |
| `@media` | Media Queries 5 |
| `::before`, `::after`, `content`, counters, `attr()` | CSS Pseudo-Elements 4; CSS Generated Content 3; CSS Lists 3 section 4; CSS 2.1 chapter 12 |
| `box-shadow`, background images, sizes and positions | CSS Backgrounds 3 |
| `linear-gradient()`, `repeating-linear-gradient()` | CSS Images 3 section 3.1 |
| `transform`, `transform-origin` | CSS Transforms 1 |
| `clip-path: inset()` | CSS Masking 1; CSS Shapes 1 section 3.1 |
| `letter-spacing`, `text-underline-offset`, `font-variant-numeric` | CSS Text 3; CSS Text Decoration 4; CSS Fonts 4 section 6.7 |
| `accent-color`, `appearance` | CSS Basic User Interface 4 |
| `<svg>`, `<rect>`, `<line>`, `<title>` | SVG 2 |
| `<input type=file>`, `FileList`, drag and drop | WHATWG HTML 4.10.5.1.18 and 6.11; W3C File API section 5 |
| The pointer: mouse boundary events, `:hover`, `:active`, `cursor`, `pointer-events`, `title` | Pointer Events' mouse event order; WHATWG HTML 4.16.3 and 3.2.6.1; CSS Basic User Interface 4 |
| `:has()` | Selectors 4 section 4.5 |

## Terms

- **Document:** one page, the tree of nodes that parsing HTML builds
  (the DOM).
- **Origin:** a page's scheme, host and port. `http://localhost:8080`
  and `http://localhost:8000` are different origins, as their ports
  differ.
- **Site:** a scheme and registrable domain, with no port, such as
  `http://example.co.uk`; what a renderer process is locked to.
- **Engine:** the JavaScript engine, as above (V8's job).
- **Host:** what the engine runs in, the browser, which gives scripts
  everything that isn't the language itself (ECMAScript calls it the
  host, and leaves to it such things as when promise jobs run).

## Showing a page

A page goes through these steps, as Chromium's do, each one's output
the next one's input:

```
URL ─► fetch ─► tokenise ─► build the tree ─► style ─► layout ─► paint ─► draw
                (HTML spec's two parsing stages)  computed   laid-out   display
                          DOM                     styles     box tree   list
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
  boxes across it in line boxes. Layout writes its results (positions,
  sizes, lines of text) onto the box tree itself. Chromium keeps them
  apart, in an immutable fragment tree (LayoutNG's physical
  fragments); tinybrowser folds that into its boxes.
- **Paint:** what to draw, in order, as a list of drawing commands:
  the display list, Chromium's name for it.
- **Draw:** the display list drawn into the window by `platform/`.

All of that up to paint runs in a renderer process, with scripts run
on the HTML spec's event loop; fetching and drawing are the browser
process's, as in Chrome (see "Processes and IPC").

## Running it

```
make -C tinybrowser
tinybrowser/tinybrowser http://localhost:8080/
```

It opens a window on the page, with the URL box above it. A URL that
doesn't parse is reported on standard error, with exit status 1.
`--print-bytecode` prints each JavaScript function's bytecode as it's
compiled. The menus: ⌘Q quits; File ▸ Open Location (⌘L); Edit's Cut,
Copy, Paste and Select All; Go ▸ Back (⌘[) and Reload (⌘R).

## Processes and IPC

```
                browser process                          renderer process
  window ─ input ─────────────────────────────────────► hit testing, events, scripts
  window ◄─ draw ◄──────────── display list ◄────────── style, layout, paint
  history, navigation ─ network thread ─ body ─────────► parse, build the DOM
  network thread ◄─── Fetch ◄────────────────────────── scripts, style sheets, fetch()
  localStorage, sessionStorage, clipboard, dialogs ◄──── the page's objects
```

A renderer has no network and no window; it can't open files or
sockets, as a sandbox stops it, so a page that takes over its renderer
still can't reach anything the browser doesn't hand it.

It's one binary. `tinybrowser URL` is the browser process
(`browser/browser.cpp`); it starts each renderer as
`tinybrowser --type=renderer`, with `posix_spawn` and one end of a
`socketpair` as file descriptor 3, and only standard input, output and
error besides. `--print-bytecode` is passed on, as the engine is in
the renderer. A renderer's console output goes to the same terminal.

- `browser/`: the browser process: navigation, history, renderers and
  their sites, the network thread, storage.
- `renderer/`: the renderer process. `RendererImpl` in `renderer.cpp`
  implements the `Renderer` interface: loading each document, input,
  style, layout and paint, and sending frames. The select drop-down
  (`SelectPopup`) is in `select_popup.cpp`, the validation bubble
  (`ValidationBubble`) in `validation_bubble.cpp`, and which elements
  can take focus, and where Tab and `autofocus` send it, in
  `focus.cpp`; the sandbox profile is `renderer.sb`.
- `ipc/`: the messages between them: the interface file, its generator
  and the channel.

`platform/` is shared: the browser uses the window and drawing, the
renderer measures text with CoreText, which Chrome's renderer sandbox
allows (`allow-font-access` in `renderer.sb`).

### Sites

Each renderer is locked to one site, from before it's given any content
until it exits, as Chrome's site-per-process is. A URL's site is its
scheme and registrable domain, with no port, as Chrome's
`SiteInfo::GetSiteForOrigin` makes it (`browser/site.cpp`):
`http://shop.example.co.uk:8080/a` is `http://example.co.uk`.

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
- **Types:** `bool`, `int32`, `uint8`, `uint16`, `uint32`, `uint64`, `double`, `string`
  (UTF-8), `string16`, `string32`, `array<T>`, `T?`, `T[N]`, enums and
  structs mapped onto the C++ ones (`[Cpp=net::Request]`), and
  variants mapped onto `std::variant`: an existing C++ one, such as
  the display list's commands, or one the file declares, generated in
  `ipc::`, such as `FetchResult`. A `Url` crosses as its serialisation and is parsed again,
  as Chrome's `url.mojom.Url` is.
- **The channel** (`ipc/channel.cpp`) carries each message as its
  length, its method, a request id for a reply, and its arguments. It
  reads and writes on the main dispatch queue. Both ends write without
  blocking, keeping what didn't fit for when the socket can take it,
  so neither waits on the other with a full socket. Messages are
  handled in order, one at a time. While a sync call waits, other
  messages that arrive are kept and handled, in order, once it
  returns.
- **A bad message:** something a renderer mustn't ask for, such as
  another site's storage, ends it, as Chrome's `ReportBadMessage`
  does, and the window shows the crash page.

`Renderer`:

| Method | What it does |
|---|---|
| `CommitNavigation(url, content_type, body)` | Loads a document from a reply's body, as Chrome's `CommitNavigation` |
| `CommitFailedNavigation(url, message)` | Loads the error page |
| `TraverseSameDocument(url, state_id)` | Back or forward within the document: its URL, `popstate` and `hashchange` |
| `Resize(width, height)` | The window's size; resizes read together make one frame, at the last size |
| `ReducedMotion(reduce)` | macOS's Reduce motion, for `prefers-reduced-motion` |
| `SetLocale(locale, time_zone)` | The system's locale (BCP 47) and time zone (IANA), for `Intl` and `Date`, sent after `ReducedMotion` |
| `Scrolled(y)` | The window scrolled |
| `MouseDown`, `MouseDragged`, `MouseUp`, `MouseMoved`, `MouseExited`, `Wheel`, `KeyEvent`, `InsertText`, `Command` | Input, as `platform::WindowClient` takes it; `Wheel` and `KeyEvent` reply whether the page took them |
| `DragOver`, `DragExited`, `Drop`, `DragSourceEnded` | A drag over the page, from it or from elsewhere: the operation it takes, the drop with any files, and the end of the page's own drag |

`RendererHost`:

| Method | What it does |
|---|---|
| `Frame(list, web_fonts, fonts, images, height, new_document)` | The page painted: its display list, and the web fonts, fonts and images it uses |
| `SetTitle`, `ScrollTo`, `ScrollIntoView` | The window |
| `ChooseFiles(multiple, accept)` | A file input's picker: the files chosen, read and registered as the renderer's blobs |
| `StartDrag(image, web_fonts, fonts, images, bounds, x, y, allowed)` | A drag from the page, with its image as a display list |
| `SetCursor(cursor)`, `SetTooltip(text)` | The cursor for where the pointer is, never `auto`, and its tooltip, empty for none |
| `Navigate(request, replace)` | A link, a form, `location` |
| `[Sync] AddHistoryEntry`, `HistoryGo`, `[Sync] HistoryLength` | `pushState` and `replaceState`, which get the entry's state id back; `history.go()`; `history.length` |
| `[Sync] Fetch(request)` | A script, style sheet or `fetch()`, through the network thread; the reply is an `ipc::FetchResult`: a response, a network error or a CORS error, each error with its message |
| `[Sync] RunModalAlertDialog`, `[Sync] RunModalConfirmDialog` | `alert` and `confirm`, sync as Chrome's are; the browser titles them with the page's origin |
| `[Sync] ClipboardText`, `SetClipboardText` | Copy and paste |
| `[Sync] StorageGetAll`, `StoragePut`, `StorageDelete`, `StorageClear` | `localStorage` and `sessionStorage` |
| `RegisterBlob`, `ReleaseBlob`, `[Sync] ReadBlob` | A blob made, dropped or read (under "Blobs") |
| `RegisterBlobURL`, `RevokeBlobURL` | `URL.createObjectURL` and `revokeObjectURL` |

### Frames and input

- The renderer lays out and paints, then sends the display list in a
  `Frame`. A `FontId` is the renderer's, so the frame carries each new
  font's family list, size, weight and style once; the browser finds
  its own font for each and maps the ids. A frame naming a font it
  never sent is a bad message. A web font's bytes go once, in the
  first frame with a font made from them, and its fonts name them by
  the renderer's id; bytes CoreText can't read, or a font naming bytes
  never sent, are a bad message.
- Images go the same way: an `ImageId` is the renderer's, and a frame
  carries each new image's pixels once (its width, height, and
  premultiplied RGBA bytes), the first frame that draws it. The browser
  makes a `CGImage` of each and maps the ids; a new document frees
  them. A frame naming an image it never sent, sending one twice, or
  whose bytes don't match its size, is a bad message.
- The window keeps the last frame and draws it, scrolled. It owns the
  scroll position and sends `Scrolled` on each change; the renderer
  keeps a copy for `scrollY` and events' coordinates, and asks for
  scrolling with `ScrollTo` and `ScrollIntoView`. A frame with
  `new_document` set scrolls to the top.
- Input goes to the renderer as messages, in order, with page
  coordinates. A key event's reply says whether the page cancelled it;
  if not, the window then gives the key to Cocoa's text input, which
  sends the text or command on. A wheel event's reply says whether the
  page scrolled something with it, such as a textarea; if not, the
  window scrolls.
- The caret blinks on a timer in the renderer, which sends a frame each
  time.

### The sandbox

The renderer applies `renderer/renderer.sb`, built into the binary, with
`sandbox_init` before it reads its first message. As Chrome's
`renderer.sb` and `common.sb`, it denies everything by default
(`deny default`), then allows only reading the system's libraries and
fonts, and the font services CoreText asks (`com.apple.fonts`,
`com.apple.FontObjectsServer`). Images are decoded in the renderer
with ImageIO, which needs nothing more. It may also read
`/private/var/db/timezone`, where `/usr/share/zoneinfo` links, for the
time zone `SetLocale` gives (`TZ`, read by the C library's `tzset` and
CoreFoundation). So no network, no files to write, and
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

## Navigation and history

As Chrome's: the browser fetches the page, then commits it to a
renderer.

1. A navigation comes from the window (the first URL, the URL box,
   Back, Reload) or from the renderer (`Navigate`, `HistoryGo`). The
   latest one asked for wins; a reply to an older one is dropped. In
   the renderer, a navigation a script asks for starts once the task
   asking for it is done, and a later one in the same task wins.
2. The browser's network thread fetches it, so the window stays live
   while it waits.
3. On the reply, the browser chooses a renderer, adds or replaces the
   history entry, and sends `CommitNavigation` with the whole body. A
   network error sends `CommitFailedNavigation` to the error-page
   renderer, which shows the error as the page's text, as Chrome shows
   an error page in the tab rather than closing it.
4. The renderer parses and runs the page, and sends a `Frame` with
   `new_document` set. Its title goes to the window with `SetTitle`:
   the page's `<title>`, or its URL if it has none.

A request a renderer sends (`Navigate`) must have an origin of the
renderer's site, or `null`; anything else is a bad message.

### History

History entries live in the browser: each entry's request, its
document's id, and its state's id. Following a link or submitting a
form after going back drops the entries ahead, as in Chrome.

- Going back (⌘[, `history.back()`, `history.go()`) to an entry with
  the current document sends `TraverseSameDocument`; otherwise it's a
  navigation, loading the page again from the network, as there's no
  cache.
- `pushState` and `replaceState` add or change an entry with
  `AddHistoryEntry`, without loading; the renderer keeps each entry's
  state by the id the browser gives back, and going back to such an
  entry fires `popstate`.
- **Reload** (⌘R) navigates to the current entry again.
- **POST:** each entry keeps its request. Going back or reloading an
  entry that came from a POST asks first, in a "Confirm Form
  Resubmission" dialog; resending repeats the POST, cancelling stays
  put.

### Links and fragments

A link's `href` is parsed against the document's URL and navigated to.
`location` and `history` changing only the fragment don't load: the
document's URL changes, a history entry is added, and `hashchange`
fires.

### Where tinybrowser does less than Chrome

- A followed link that differs only by its fragment loads the page
  again from the top; scrolling to the fragment's element isn't done.
- `<base href>` is ignored.
- A history entry's state lives with its document: going back to an
  entry whose document is loaded again gives `history.state` null.
- No forward command in the window (`history.forward()` works).
- A form's `target` is ignored: everything loads in the one window.

## The network

Every request goes through `net/fetch.cpp`, WHATWG Fetch's "main
fetch", in front of the HTTP client in `net/http.cpp`, which sends one
request and follows no redirects. In the browser process, requests run
on one network thread (`browser/network.cpp`), one at a time, so the
window never waits on a socket. Its result, and the `Fetch` message's
reply, is an `ipc::FetchResult`, a variant of three: a response, a
network error, or a CORS error. Each error carries its message; a CORS
error's is Chrome's console message. A renderer's requests come
as sync `Fetch` calls, so CORS is checked in the browser, as Chrome's
network service checks it; a request whose origin isn't of the
renderer's site is a bad message.

### The HTTP client

`net/http.cpp` is Fetch's HTTP-network fetch, sending a request over a
socket as RFC 9112 says.

- The host is looked up with `getaddrinfo`, and each address tried in
  turn until one connects.
- The request is `<method> <path>?<query> HTTP/1.1`, never with the
  fragment, with the request's headers and these:
  - `Host`, the host and the port if it isn't the default.
  - `User-Agent: tinybrowser/0.1`. Fetch encourages browsers to start
    it with `Mozilla/5.0 (` for old sites' sake; there are none here.
  - `Connection: close`: one request per connection.
  - `Content-Length`, with a body.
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

### Requests

A request carries a method, a URL, headers and a body, and, as
Fetch's does:

- **Its origin:** the page's that asks for it, or none for what the
  user asks for, such as the first URL or one typed in the URL box.
- **Its destination:** a document, a style sheet, a script, an image
  or `fetch()`. Without an `Accept` header, it gets its destination's:
  `text/html,application/xhtml+xml,application/xml;q=0.9,*/*;q=0.8`
  for a document, `text/css,*/*;q=0.1` for a style sheet,
  `image/png,image/svg+xml,image/*;q=0.8,*/*;q=0.5` for an image,
  `*/*` otherwise.
- **Its body:** a list of elements, as Chrome's `ResourceRequestBody`
  is: bytes, or a blob by its id. The browser puts the blob's bytes in
  before sending; a renderer naming a blob it doesn't hold is a bad
  message.
- **Its mode:** `navigate` for a document; `no-cors` for a style sheet,
  a classic script, or an image without `crossorigin`; `cors` for `fetch()`, a module script, and a
  classic script with a `crossorigin` attribute; and `fetch()`'s
  `mode` option can ask for `same-origin` or `no-cors`.
- **Its credentials mode:** `omit`, `same-origin` or `include`, from
  `fetch()`'s `credentials` option or a script's `crossorigin`
  or an image's `crossorigin` (missing is `include`,
  `use-credentials` is `include`, any other value `same-origin`); a
  module's imports are fetched with its credentials mode.
  tinybrowser has no cookies, so nothing more is sent; the mode only
  changes what the CORS check accepts.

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

A `blob:` URL isn't sent anywhere: it's served by the browser's blob
store, as Fetch's scheme fetch says. Only `GET` is allowed; the reply
is 200 with the blob's bytes, `Content-Length` and, if it has one, its
type as `Content-Type`. A URL not in the store, or one made by another
origin, is a network error; so is a `blob:` URL fetched in `cors` mode
from another origin, as main fetch fails any non-HTTP(S) URL that
isn't same-origin. A blob URL's origin is the one in its path
(`blob:http://localhost:8080/…` is `http://localhost:8080`), as the URL
spec says for `http` and `https`.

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

Fetch's "HTTP-redirect fetch": a `301`, `302`, `303`, `307` or `308`
with a `Location` is followed, that URL parsed against the reply's
own; one with no `Location` is the reply.

- It's an error if the URL doesn't parse, if it isn't `http:` or
  `https:` (and `https:` then fails, as there's no TLS), or if it's
  the 21st redirect. A `Location` with no fragment keeps the
  request's.
- A 301 or 302 to a POST, or a 303 to anything but a GET or HEAD,
  becomes a GET with no body and without its `Content-` headers; 307
  and 308 keep the method and body.
- A redirect to a URL with a username or password fails a CORS
  request; `Authorization` is dropped once a redirect goes to another
  origin; the CORS check runs on every redirect's reply too; and a
  preflight runs again for the new URL if it needs one.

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

### Where tinybrowser does less

- No TLS, no keep-alive, no cache and no cookies, so `credentials`
  changes only the checks.
- No timeouts: a server that never answers holds up the network
  thread, and every request queued behind it.
- No `redirect` option for `fetch()`: redirects are always followed.
- No `Range` requests for `blob:` URLs.
- Errors in a cross-origin classic script aren't muted to "Script
  error.": tinybrowser fires no `error` event at the window for a
  script's errors, so there's nothing for the page to see.

## URLs

`net/url.cpp` is the URL spec's basic URL parser, a state machine over
code points, and its serialiser. A URL is a scheme, a username and
password, a host (or none), a port (none when it's the scheme's
default, such as 80 for `http`), a path (a list of segments, or one
opaque string for URLs such as `mailto:x`), a query and a fragment.
It parses relative URLs against a base.

Hosts are parsed as the spec says: an IPv6 address in brackets, an
IPv4 address (with its old forms, such as `0x7f.1`), or a domain,
which is percent-decoded, lowercased, and refused if it holds a
forbidden code point; a URL whose scheme isn't special (`http`,
`https`, `ws`, `wss`, `ftp`, `file`) gets an opaque host instead.

### Where tinybrowser does less

- Non-ASCII domains fail to parse. The spec turns them into ASCII with
  Unicode's IDNA processing (UTS 46), large tables of its own.
- `file:` URLs fail to parse, as nothing here reads files; their
  states are mostly Windows drive-letter rules.
- No "state override": setting a part of `location` or a `URL` builds
  the new URL's text and parses it, rather than running the parser
  from that part's state.
- Validation errors aren't reported; they're the spec's notes for
  authors, not failures.

## Decoding and HTML parsing

### Decoding

`html/input.cpp` turns the page's bytes into text as the Encoding spec
decodes UTF-8, and nothing else:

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
- A `Content-Type` other than `text/html` is refused, and the error
  page says why; no `Content-Type` is taken as `text/html`.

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

Tree construction switches the tokeniser's state after some start
tags: to RCDATA for `title` and `textarea`; to RAWTEXT for `style`,
`xmp`, `iframe`, `noembed`, `noframes` and, as scripting is on,
`noscript`; to script data for `script`; and to PLAINTEXT for
`plaintext`.

### Tree construction

`html/tree_builder.cpp` is the HTML spec's tree construction (section
13.2.6), with its names: the insertion modes, all 21; the stack of
open elements and its scopes; the list of active formatting elements
with its markers, its Noah's Ark clause and reconstructing; the
adoption agency algorithm; foster parenting for content misplaced in
tables; generating implied end tags; resetting the insertion mode; the
`template` insertion modes; and foreign content, so `<svg>` and
`<math>` and what's in them get their namespaces and their tag and
attribute names' proper case.

- It runs with scripting enabled, and pauses at each `</script>` for
  the page to run it (see "Scripts in a page").
- The fragment parsing algorithm (13.4), parsing as if inside a
  context element, is there for `innerHTML`.
- The form elements are made as classes of their own (see "Forms").
- Quirks mode is worked out from the DOCTYPE and kept on the
  document, for tree construction (`<table>` closing a `<p>`) and for
  selectors.

### Where tinybrowser does less

- The parts that serve features from later in the spec's list: the
  Sanitizer API, custom elements, declarative shadow roots, and
  `template` patching (`<template for>`).
- Changing the encoding on a `<meta charset>`, as only UTF-8 is read.
- No `document.write`.

## The DOM

`dom/` holds the document's nodes, as WHATWG DOM names them: the
document, doctypes, elements, text, comments, processing
instructions, document fragments (for a `template`'s contents), and
shadow roots. An element has a namespace (HTML, SVG or MathML), a
local name and attributes; an attribute may have a namespace and
prefix too, as `xlink:href` does.

- The document owns every node it creates, in one list, and the tree
  links them with plain pointers, so moving a node, as the parser does
  with misnested tags, is only relinking. Nodes live as long as their
  document, as in Blink, where the garbage collector frees them.
- Strings are code points (`std::u32string`). The DOM's are UTF-16, so
  text crossing to scripts is converted.
- The document keeps the focused element, and its quirks mode.
- **Shadow roots:** as in Blink, each form control draws its contents
  from a user-agent shadow tree: nodes of its own that the page can't
  see, attached to the control (its shadow host). Building boxes,
  layout and paint walk the flat tree: a shadow host's shadow tree
  takes the place of its children, which aren't shown, as a user-agent
  shadow root has no slot. Elements in a shadow tree carry a
  pseudo-element name, as Blink's do (its "shadow pseudo ID"), for
  style sheets to reach them by.

## CSS

`css/` holds everything up to each element's computed style; `layout/`
uses it. Styles are computed again for each layout, as `vw` and `vh`
depend on the window's size, and the page's state may have changed.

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

### Where styles come from

- The default style sheet, `css/html.css`: the CSS the HTML spec's
  Rendering section gives, for the elements and properties tinybrowser
  supports, plus Chrome's rules for form controls; built into the
  binary and parsed once. It's the user-agent origin, as Chrome's
  `html.css` is.
- Presentational hints, from old attributes, in `css/hints.cpp`, as
  the HTML spec's Rendering section maps them: `bgcolor`, `text`,
  `link` and the margin attributes on `body`; `align` on `div`, `p`
  and headings; `width`, `height` and `border` on `table`, `td`, `th`
  and `img`; `color` and `size` on `font`; and the table attributes
  (under "Tables"). As the HTML spec says, they enter the cascade as
  author-level declarations with zero specificity, before the page's
  own CSS.
- The page's style sheets, in tree order: each `<style>` element's
  text, and each `<link rel=stylesheet href>`, fetched as `no-cors`
  with credentials, once per URL, and waited for. A style sheet that
  fails to load is skipped. Each is parsed once: a `<style>`'s cached
  by its text, as Blink's `StyleEngine` caches inline sheets, a link's
  by its URL, both until the next document.
- `style="..."` attributes, parsed as a block's contents.

### Selectors

`css/selectors.cpp` parses and matches Selectors Level 4's commonly
used core: type selectors and `*`; `.class` and `#id`; attribute
selectors (`[a]`, `=`, `~=`, `|=`, `^=`, `$=`, `*=`, with the `i` and
`s` flags); the descendant, `>`, `+` and `~` combinators; `:not()`,
`:is()` and `:where()`; and the pseudo-classes:

- Structural: `:root`, `:empty`, `:first-child`, `:last-child`,
  `:only-child`, `:nth-child()` and `:nth-last-child()` (with `An+B`),
  `:first-of-type` and the rest of that family.
- Links: `:link` and `:any-link`.
- Forms and focus, from Selectors 4 and the HTML spec: `:checked`
  (following checkedness and selectedness, not the attributes),
  `:disabled` and `:enabled`, `:focus`, `:focus-visible`,
  `:focus-within`, `:placeholder-shown`, `:required` and `:optional`,
  `:read-only` and `:read-write`, `:valid` and `:invalid`,
  `:user-valid` and `:user-invalid`.
- Dialogs: `:modal`, a dialog shown with `showModal()`.
- The pointer, HTML 4.16.3: `:hover`, the element the pointer is over
  (the document's `hovered`), and `:active`, the one the button went
  down on, until it comes up (`active`); each also matches their flat
  tree ancestors and a label's labeled control when the label matches.
- `::before` and `::after` (also written `:before` and `:after`, as
  CSS 2 did), whose styles are computed for each element from the
  rules ending in them, inheriting from the element; one no rule styles
  has none.
- Relational: `:has()`, Selectors 4 section 4.5: a list of relative
  selectors, unforgiving, with no `:has()` or pseudo-element in it.
  Each starts with a combinator, a descendant one if none is written,
  that joins it to the `:has()` element, its anchor, kept as its
  leftmost compound. It matches if one of them matches an element its
  combinator reaches: a descendant for a descendant or child
  combinator, a later sibling or a descendant of one for `+` and `~`.
  Its specificity is its most specific argument's, as `:is()`'s is.

A selector it doesn't know, `:hover` or `::before` among them, makes
its rule invalid, as browsers treat a selector they don't support. The
pseudo-elements are `::placeholder` and the internal ones the default
style sheet uses for form controls (under "Forms"), which match parts
of a shadow tree; and `::backdrop`, whose style is computed for an
element in the top layer from the rules ending in it (under
"Dialogs").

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
appearance.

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
behave as `unset`, the spec's "invalid at computed-value time". A
declaration with `var()` is substituted and parsed once per element,
for all the longhands of a shorthand.

In shadow trees, an element inherits from its parent there, the top
ones from the host. The default style sheet's rules match inside
shadow trees, but a combinator never crosses out of one. The page's
rules reach a shadow element only through a pseudo-element.

### Properties and values

The properties, each with its initial value, whether it's inherited,
and its shorthands:

- Positioning: `position` (`static`, `relative`, `absolute`, `fixed`,
  `sticky`), `top`, `right`, `bottom` and `left` with their `inset`
  shorthand (which sets the physical ones, as `margin` does), and
  `z-index`. `absolute` and `fixed` blockify `display` (CSS Display 3
  section 2.7: `inline-flex` to `flex`, `inline-grid` to `grid`,
  `inline-table` to `table`, the rest to `block`); the display before
  that is kept, as Blink's `OriginalDisplay`, for the static position.
- Display and the box model: `display` (`none`, `block`, `inline`,
  `inline-block`, `list-item`, `flex`, `inline-flex`, `flow-root`,
  `grid`, `inline-grid`, and the table values); `margin`, `padding`,
  `border` (widths, styles and colours, with every shorthand),
  `border-radius`, `width`, `height`, the `min-` and `max-` sizes,
  `box-sizing`, `aspect-ratio` and `overflow`. Widths, heights and
  their `min-` and `max-` take CSS Sizing 3's `min-content`,
  `max-content` and `fit-content`: a width is then the box's
  min-content or max-content width, or fit-content's, the available
  width clamped between the two; as heights they're `auto`, and as
  `min-height` or `max-height` no limit, as Sizing 3 says of block
  sizes.
- Images: `object-fit`.
- Colour and backgrounds: `color`, `background-color`, `opacity`;
  `background-image` (layers of `none`, `linear-gradient()`,
  `repeating-linear-gradient()` or `url()`, which isn't drawn),
  `background-size` and `background-position`, each a list matched to
  the images; and the `background` shorthand, which sets those and the
  colour, its repeat, attachment and box keywords read past.
- Effects: `box-shadow`, `transform` (`matrix()`, `translate()`,
  `scale()`, `rotate()`, `skew()` and their one-axis forms) and
  `transform-origin` (one or two positions), and `clip-path` (`none`
  or `inset()`). These and the background images are kept as tokens
  and parsed again when computing, for their lengths and
  `currentcolor`.
- Generated content: `content` (`normal`, `none`, or strings,
  `counter()`, `counters()` and `attr()`), `counter-reset`,
  `counter-increment` and `counter-set`.
- Fonts and text: `font-family`, `font-size`, `font-weight`,
  `font-style`, the `font` shorthand, `line-height`, `text-align`,
  `text-decoration` (`underline`, `overline`, `line-through`, with its
  colour), `white-space` (all five values), `list-style-type` and
  `list-style-position`; `letter-spacing` (`normal` or a length),
  `text-underline-offset` (`auto` or a length or percentage, of 1em),
  and `font-variant-numeric`'s keywords, one of each group, set as
  their OpenType features (`lnum`, `onum`, `pnum`, `tnum`, `frac`,
  `afrc`, `ordn` and `zero`).
- Flexbox: `flex-direction`, `flex-wrap`, `flex-flow`, `flex-grow`,
  `flex-shrink`, `flex-basis`, `flex`, `order`, `justify-content`,
  `align-items`, `align-self`, `align-content`, and `gap`, `row-gap`
  and `column-gap`.
- Grid and tables: under "Layout".
- For form controls: `outline` (`outline-style`, with `auto`;
  `outline-width`, `outline-color` and `outline-offset`), Blink's
  `-webkit-text-security`, `accent-color` (a checked checkbox's or
  radio's fill, its mark white, or black on a light accent), and
  `appearance`: `none` leaves a checkbox, radio or select its
  primitive appearance, its box alone, and every other value is
  `auto`, as CSS Basic User Interface 4 makes the compatibility ones.
  The default style sheet gives `input`, `select`, `button`,
  `textarea`, `meter` and `progress` `appearance: auto`, as the HTML
  spec's rendering section does.
- Custom properties.

Values, from CSS Values 4 and CSS Color 4: lengths in `px`, `em`,
`rem`, `ex` and `ch` (half an em each, CSS Values' fallback for when
the font isn't measured), `vw` and `vh` (and the small, large and
dynamic `svw`, `lvw`, `dvw`, `svh`, `lvh` and `dvh`, all the same here,
as the window has no toolbars that come and go), and `pt`, `pc`,
`in`, `cm`, `mm` and `Q`; percentages; numbers; colours as hex (3, 4,
6 or 8 digits), `rgb()` and `rgba()`, `hsl()` and `hsla()` (both the
comma and space syntaxes), the 148 named colours, `transparent`,
`currentColor`, and the system colours the default style sheet uses
(`Canvas`, `CanvasText`, `LinkText` and the like); and the CSS-wide
keywords.

Math functions, CSS Values 4 section 10: `calc()`, `min()`, `max()`
and `clamp()`, nested and with `()`, wherever a length, percentage or
number is allowed (grid track sizes included), with the keywords `e`,
`pi`, `infinity`, `-infinity` and `NaN`:

- **Parsing:** section 10.8's grammar, `+` and `-` needing whitespace
  on both sides, at most 32 deep or 32 arguments. `clamp(A, B, C)` is
  `max(A, min(B, C))`, either bound perhaps `none`.
- **Types** (section 10.9): each value has a power of length, 0 for a
  number and 1 for a length; `+`, `-`, `min()` and `max()` need equal
  ones, `*` adds them and `/` takes one away. The result must be what
  the property takes, else the declaration is invalid, so
  `calc(1px + 2)` and `width: calc(0 + 5px)` are. A percentage counts
  as a length where the property's percentages are of a length, as a
  number for `opacity`, and isn't allowed where the property takes
  none.
- **Computed value:** lengths become pixels. Without a percentage,
  the result is a pixel length or number; with one that isn't
  resolved at computed-value time, it stays a tree
  (`css::Calc`), simplified as far as it can be (section 10.10.1), and
  layout works it out against the percentage's basis. `font-size` and
  `line-height` resolve theirs at once.
- **Range** (section 10.12): only the top-level result is kept in the
  property's range, so `width: calc(5px - 10px)` is 0 where
  `width: -5px` is invalid; `NaN` is 0 and infinities the largest
  length Blink keeps (a `LayoutUnit`'s, 33554431px). Where an integer
  is wanted, a number is rounded.

Fonts: `font-family` is a list, tried in order with CoreText:
`serif` is Times, `sans-serif` Helvetica, `monospace` Menlo,
`system-ui` and `-apple-system` the system font (San Francisco), and
any other name an installed family, unless `@font-face` names it (under
"Web fonts"). For an installed family, a weight of 600 or more is bold,
and `italic` and `oblique` italic. The keyword sizes are CSS Fonts 4's
scale around `medium`, 16px.

### Media queries

`@media` (Media Queries 5), in `css/media.cpp`: the style rules in it,
nested ones too, apply while its query list matches. A style rule
keeps the lists of the `@media` rules it's in, and the cascade skips it
unless all match.

- **Grammar** (section 3): a comma-separated list of queries, each
  `[not | only]? <type> [and <condition>]?` or a condition; a
  condition is `not` one term, or terms joined by `and`, or by `or`,
  never both at one level; a term is a condition or a feature in
  parentheses, or anything else in a function or parentheses, which is
  unknown. A query that doesn't parse is `not all`.
- **Types:** `all` and `screen` match; `print`, the deprecated ones and
  any other don't.
- **Features:** `width`, the viewport's, in a plain (`width: 40rem`),
  `min-` or `max-` (`>=` and `<=`), or range form (`width <= 40rem`,
  `400px < width <= 700px`), or alone (true unless it's 0); and
  `prefers-reduced-motion`, `reduce` or `no-preference`, or alone (true
  if `reduce`). Lengths' `em` and `rem` are 16px, the initial font
  size (section 1.3). Any other feature is unknown.
- **Evaluation:** Kleene's three-valued logic, the negation of unknown
  unknown; a query whose value is unknown is `not all`, so false. A
  list matches if any query does; an empty one always does.
- **Reduce motion** is macOS's setting, which the browser reads and
  sends in `ReducedMotion` when a renderer starts and whenever it
  changes.
- **Restyling:** a new viewport size or Reduce motion setting restyles
  the whole document, as a new viewport already did (under "Updating
  the page").

### Web fonts

`@font-face` (CSS Fonts 4 section 4), in `fonts/font_faces.cpp`, as
Blink's `CSSFontSelector` and `FontFaceSet`:

- **The rule:** its descriptors, the last of each counting and one
  that doesn't parse ignored: `font-family` (one name, not a generic
  one); `src`, a list of `url()`s, each perhaps with `format()` and
  `tech()`, of which those in a format tinybrowser reads (`woff2`,
  `woff`, `truetype`, `opentype` and their `-variations`, or none
  given) are kept, `local()` being skipped; `font-weight`, `auto` or a
  range, a reversed one swapped; `font-style`, `normal`, `italic` or
  `oblique` (its angles read past); and `font-display`. Without a
  family or a source it can use, it isn't considered. URLs are
  relative to the style sheet's, or for a `<style>`, its document's.
- **Matching** (section 5): each family in `font-family` in turn. One
  `@font-face` names hides an installed family of that name. Its faces
  are narrowed by style (italic wanting italic, then oblique, then
  normal; normal the other way round), then by weight: a face whose
  range holds it, else for a weight from 400 to 500 the nearest above
  up to 500, then below, then above 500; below 400, the nearest below,
  then above; above 500, the nearest above, then below. A family
  without faces is an installed one, if there is one. A loaded face's
  weight axis, if it has one, is set to the weight, clamped to the
  face's range.
- **Loading:** a face loads only when text needs it, its sources tried
  in order, fetched in a task of its own with CORS for a `font`
  destination; the first CoreText reads is its font. CoreText reads
  WOFF2 and WOFF itself.
- **`font-display`** (section 4.9): while a face loads, the families
  after it stand in, invisible in its block period, shown in its swap
  period; in its failure period it has failed for good. The periods
  are Blink's, with the spec's recommended limits of 100ms and 3s from
  when the load started: `auto` and `block` block until 3s, then swap;
  `swap` swaps at once; `fallback` blocks until 100ms, swaps until 3s,
  then fails; `optional` blocks until 100ms, then fails.
- **When one changes** (loads, fails or reaches another period), the
  whole page is laid out again: the box tree is built afresh, so no
  layout result is kept. Blink lays out only the text using it.

Where tinybrowser does less:

- No `unicode-range`, `font-stretch`, `font-feature-settings` or
  `size-adjust` descriptors, nor `local()`, nor the `FontFace` API or
  `document.fonts`.
- No synthetic bold or italic for a web font face that lacks them.
- `font-display: optional` here follows the spec's periods; Blink,
  with a document, never draws its text invisible.

### Animations and transitions

CSS Animations 1 and CSS Transitions 1, timed as Web Animations 1
times them, in `css/animations.cpp`; values in between in
`css/interpolation.cpp`, by each property's value type.

- **Properties:** `animation-name`, `-duration`, `-timing-function`,
  `-delay`, `-iteration-count`, `-direction`, `-fill-mode` and
  `-play-state`; `transition-property`, `-duration`,
  `-timing-function` and `-delay`; each a comma-separated list, matched
  by index when used, shorter lists repeated and longer ones cut
  (section 4.2 of each). `transition-property` keeps names it doesn't
  know, so the lists still line up; `all` is every property that isn't
  discrete; a shorthand is its longhands; the last item for a property
  wins.
- **Shorthands:** `animation` (section 4.9) and `transition` (section
  2.5): each item's parts in any order, the first `<time>` the duration
  and the second the delay; a keyword another part can take (`ease`,
  `infinite`, `alternate`, `both`, `paused`) is that part, not a name;
  a part left out is its initial value. `none` in `transition` only as
  its one item.
- **Easing** (CSS Easing 1): `linear`, `ease`, `ease-in`, `ease-out`,
  `ease-in-out`, `cubic-bezier()` (x within [0, 1]), `steps()` with
  `jump-start`, `jump-end`, `jump-none`, `jump-both`, `start` and
  `end`, `step-start` and `step-end`. A curve's y at x is found by
  Newton's method, then bisection.
- **`@keyframes`** (section 3), also `@-webkit-keyframes`, and inside
  `@media`: a name that's a `<custom-ident>` (not `none` or a CSS-wide
  keyword) or a string; keyframe selectors `from`, `to` and
  percentages from 0% to 100%, a block with any other ignored;
  `!important` declarations and `animation-*` ignored but
  `animation-timing-function`, the easing to the next keyframe. Of
  rules with a name, the last whose media match is used.
- **Timing** (Web Animations 1 section 4.5): an animation's local time
  is the timeline's time less when it started, held while
  `animation-play-state` is `paused`. Before its delay it's in the
  before phase, then active for its duration times its iteration
  count, then after. With `backwards` or `both` the before phase shows
  progress 0, with `forwards` or `both` the after phase the end of its
  last iteration; otherwise those phases have no effect. The iteration
  progress, reversed by `reverse`, by `alternate` on odd iterations
  and `alternate-reverse` on even ones, picks the keyframes either
  side; the easing of the one before (a keyframe's own, else
  `animation-timing-function`) eases between them.
- **Keyframe values:** each keyframe's declarations are computed for
  the element over its style from the cascade, `var()` included; a
  property missing at 0% or 100% takes that style's value there
  (section 3). Several animations of one property: the last in
  `animation-name` wins (section 4.2).
- **Names matched** (section 4.2): the new `animation-name` list is
  matched with the running animations from its end, each name taking
  the last running one of that name, which keeps running with the new
  timing as if it had always had it; the rest start, those left over
  are cancelled. A name with no `@keyframes` runs nothing.
- **Transitions** (section 3): at each style change, for each property
  a `transition-property` item matches or that has a transition, the
  section's steps as numbered: a new transition from the style before
  the change to the style after when they differ, can be combined, and
  the combined duration is above 0; a running transition whose end no
  longer matches cancelled, and replaced by one from where it is, or,
  going back to where it came from, by a reversed one shortened by the
  reversing shortening factor. Completed transitions are kept by their
  end values, for step 1's check. The style before is the last one
  given, with animations and transitions; the style after is the
  cascade's, with animations. A property an animation animates starts
  no transition. During its delay a transition shows
  its start value.
- **The cascade** (CSS Animations 1 section 2): animations' values go
  over everything but `!important` declarations, which the cascade
  reports per property; transitions' over everything.
- **Values in between,** by each property's type; anything else is discrete, the first value
  before progress 0.5 and the second after, and isn't transitioned:
  - Colours (`color`, `background-color`, the border colours,
    `outline-color`, `text-decoration-color`, `accent-color`, `fill`,
    `stroke`) in sRGB with premultiplied alpha; `auto` and `none` are
    discrete.
  - Lengths and percentages (the insets, margins, paddings, radii,
    sizes, gaps, `flex-basis`, `stroke-width`, `transform-origin`):
    lengths with lengths and percentages with percentages; otherwise a
    `calc()` of both. Keywords (`auto`, `none`, `normal`, the intrinsic
    sizes) are discrete. Those that can't be negative are clamped at 0.
  - Numbers: `opacity`, `fill-opacity` and `stroke-opacity` (clamped to
    [0, 1]), `flex-grow`, `flex-shrink`, `font-size`, the border and
    outline widths, `outline-offset`, `letter-spacing`,
    `text-underline-offset`, `border-spacing`; integers rounded:
    `font-weight` (1 to 1000), `z-index` and `order`; `line-height` a
    number with a number or a length with a length.
  - `transform` (CSS Transforms 1 section 9): `none` against a list is
    that list's identity functions, as is the missing end of a shorter
    list; functions of the same kind go pair by pair; from the first
    pair that differs, the rest of each list becomes a matrix,
    interpolated by section 11.2's 2D decomposition (translation,
    scale with a flipped axis as a negative scale, angle never the long
    way round, and the rest of the matrix).
  - `background-position` and `background-size`: layer by layer, the
    lists repeated to their lowest common multiple; a position from the right or bottom
    against one from the left or top becomes `calc(100% - x)`; a size
    axis by axis, `cover`, `contain` and `auto` discrete.
  - `box-shadow`: shadow by shadow, the shorter list padded with
    transparent shadows of no size; `inset` against outset is discrete.
- **`display: none`** on the element or an ancestor cancels its
  animations and transitions; shown again, its animations start afresh
  and nothing transitions from how it was. One taken out of the
  document loses them, cancelled.
- **Events** (CSS Animations 1 section 5.2, CSS Transitions 1 section
  6): `animationstart` when the active phase begins (with an elapsed
  time of the negative delay skipped), `animationiteration` at each new
  iteration but the end (its index times the duration),
  `animationend` (the active duration), `animationcancel` for one
  cancelled while active; `transitionrun` when made, `transitionstart`
  after its delay, `transitionend` and `transitioncancel` (the time
  since its delay). An animation that starts and ends between two
  frames fires both. They're `AnimationEvent` and `TransitionEvent`,
  bubbling and not cancelable, fired in a task after the style update
  that made them.
- **The frame clock:** the timeline's time is the renderer's clock in
  ms, set before each style update (`StyleEngine::set_time`). While
  anything changes with time (an animation not paused or finished, or
  a running transition), the renderer styles, lays out and paints
  again every 16ms, restyling just those elements (marked dirty), and animated GIFs share
  the same clock (under "Images").

Where tinybrowser does less:

- No `::before` and `::after` animations, `animation-composition`,
  `animation-timeline`, `transition-behavior`, `linear()` easing, or
  the Web Animations API (`element.animate()`, `getAnimations()`).
- No `onanimationstart` and the like as event handler attributes;
  listeners only.
- A keyframe's `font-size` doesn't change the `em`s of its other
  values, and children inherit an animated value only by being styled
  again.
- `steps()` has no before flag; a transform list that differs and
  translates by a percentage is discrete, as its matrix needs the box.
- Each frame lays out the whole page again, for `transform` and
  `opacity` too.

### Where tinybrowser does less

- A math function giving a number with a length in it
  (`calc(1em / 1px)`) isn't taken, as working it out needs the element.
- At-rules are parsed and kept, with their blocks' declarations and
  rules, but only `@font-face`, `@media` and `@keyframes` apply: no `@import`,
  `@supports` or `@layer`. An `@font-face` inside `@media` isn't
  used.
- Nested style rules (CSS Nesting) are parsed but not applied.
- No user style sheet, and no layers.
- No background images, `float` or `visibility`.

## Layout

`layout/` builds the box tree from the DOM and computed styles, then
lays it out for the window's width and height.

### The box tree

The box tree follows CSS 2.1's visual formatting model (section 9.2),
from the flat tree: an element whose `display` is none makes no boxes,
nor do its children; a block's children are either all blocks or all
inline, with runs of inline content beside a block wrapped in
anonymous block boxes; and an inline element holding a block is broken
around it, the pieces each side in their own anonymous blocks.

A block box (`layout/box.h`'s `BlockBox`) holds its element, its
computed style, and either child blocks or inline content: text runs,
line breaks, the starts and ends of inline boxes, and atomic inlines
(`inline-block`, `inline-flex` and the like). Layout then sets, on the
same box, its border box relative to the box that placed it (under
"Updating the page"), its used margins, borders and padding, its lines of text fragments, and a list item's
marker. Table boxes also carry their table-only data (`table`),
present only on them: a variant with one struct per table role, so a
cell's paint data exists only on cells and the columns only on the
table grid box.

### Block and inline

Normal flow, as CSS 2.1's box model and visual formatting rules say:

- Block widths as CSS 2.1 section 10.3.3 has them: margins, borders,
  padding and width add up to the containing block's width, with
  `auto` margins centring a block of fixed width; `min-width` and
  `max-width` (10.4); `box-sizing`. The outermost is as wide as the
  window.
- Heights: content height for `auto`, else the given height, with
  `min-height` and `max-height` (10.6.3, 10.7). A percentage height
  counts only where the containing block's height is fixed.
- Vertical margins collapse as CSS 2.1 section 8.3.1 says: between
  siblings, between a block and its first or last child when no
  border, padding or clearance separates them, and through empty
  blocks.
- Text is laid out in line boxes across the block, as CSS Text 3 says:
  whitespace collapses first (a run of spaces, tabs and newlines is one
  space, and spaces at the start and end of a line go), then lines
  break at spaces, before a word that won't fit. A word longer than
  the line overflows it. `white-space` decides what collapses and
  where lines may break.
- Inline formatting: text in each run's own font and colour; inline
  elements' horizontal margins, borders and padding take room on the
  line, and their backgrounds and borders are drawn on each line they
  cover; a line is tall enough for every inline box on it, each
  centred in its `line-height` with half the leading above and half
  below, aligned at the baseline (CSS 2.1 section 10.8).
  `line-height: normal` is the font's own line spacing (its ascent,
  descent and line gap, from CoreText), which CSS 2.1 leaves to the
  browser.
- `text-align` (`left`, `right`, `center`, `justify`, `start`, `end`),
  a line too long for its box being start-aligned, so it overflows at
  the end;
  `text-decoration` drawn across the decorating box's text and its
  inline descendants', as CSS Text Decoration 3 propagates it.
- Intrinsic widths (min-content and max-content, for shrink-to-fit,
  flex and grid) are a box's content's, or its own fixed `width`, kept
  within its fixed `min-width` and `max-width`, as Blink's
  contributions are. A line may break around an inline-block only
  where its block's `white-space` wraps, so under `nowrap` a row of
  them is one unbreakable piece.
- `inline-block`: laid out as a block of shrink-to-fit width (CSS 2.1
  section 10.3.9) sitting on the line, its baseline that of its last
  line.
- List items: a marker outside the box, to the left of its first line,
  for `disc`, `circle`, `square`, `decimal`, `lower-alpha`,
  `upper-alpha`, `lower-roman` and `upper-roman`, counted among the
  list's items.
- `overflow` other than `visible` clips a box's contents at its
  padding box, with no scrollbars (macOS's overlay scrollbars take no
  room either).

### Flexbox

`layout/flex.cpp`: CSS Flexible Box Layout 1's layout algorithm
(section 9), in its order: flex items (with anonymous ones around
text), `order`, the flex base and hypothetical main sizes, collecting
items into lines, resolving flexible lengths with freezing, cross
sizes with baseline alignment and stretching, `justify-content` and
auto margins, `align-items` and `align-self`, `align-content`, and
`gap`. A flex item's automatic minimum size is its min-content width.

### Grid

CSS Grid Layout Level 1, all of it but absolutely positioned items,
in `layout/grid.cpp`, with its names. Subgrid and masonry are later
levels.

The properties (values parsed in `css/grid_values.cpp`):

- `display: grid` and `inline-grid`.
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
- `justify-items` and `justify-self`, beside `align-items` and
  `align-self`; and `justify-content` and `align-content` across the
  grid's tracks.
- The shorthands `grid-row`, `grid-column`, `grid-area`,
  `grid-template` and `grid`, as section 7.4, 7.8 and 8.4 expand them.

Grid items, as section 6 says: each child element is an item, its
`display` blockified; each run of text is wrapped in an anonymous
item, unless it's only whitespace; items are in `order`-modified
document order.

Layout, in section 11's order:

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
   tracks. Rows use the columns' sizes for each item's width.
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

Where tinybrowser does less than the spec:

- Section 11.1 sizes the columns again if an item's min-content width
  changed with its height; nothing's width depends on its height in
  tinybrowser, so that pass is never needed and isn't there.
- Space spread across flexible tracks goes by their flex factors,
  even where they sum to under 1, where the spec shares part of it
  equally.

### Tables

CSS Tables Level 3's algorithms, in `layout/table.cpp`, with its names.
It's an Editor's Draft marked "not ready for implementation", but it's
the only full definition: CSS 2.1 leaves automatic table layout to the
browser (section 17.5.2.2 is non-normative), and Tables 3 says in
places that it changes CSS 2.1 to match what browsers do. Which slots
each cell covers is the HTML spec's "forming a table" algorithm
(section 4.9.12.1), which Tables 3 uses.

Properties and defaults:

- `display`'s table values make table boxes.
- `table-layout` (`auto` or `fixed`), `border-collapse` (`separate` or
  `collapse`), `border-spacing` (one or two lengths), `caption-side`
  (`top` or `bottom`) and `empty-cells` (`show` or `hide`), with their
  initial values and inheritance as Tables 3 gives them.
- `vertical-align` on table cells: `baseline`, `top`, `middle` and
  `bottom` (any other value is `baseline` there, as Tables 3 says).
- The default style sheet has the HTML spec's table rules (section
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
  `align=center` on `table`.

Boxes, as Tables 3 section 2.2 fixes them up:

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

Layout, in section 3.2's order:

1. The grid: the HTML forming-a-table algorithm over the rows, row
   groups (the first `thead` first, the first `tfoot` last), columns
   and cells, with `colspan`, `rowspan` (`rowspan=0` reaching the end
   of its row group) and `span`; boxes from other elements act like
   their HTML equivalent without attributes. Then track merging (rows
   only in fixed mode).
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

Borders:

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
- No `visibility: collapse`, as there's no `visibility`; `align=left`
  and `align=right` on a table wait for floats; `background`
  attributes wait for background images.

### Generated content

An element's `::before` and `::after` (CSS Pseudo-Elements 4 section
4) generate boxes as its first and last children, of the kind their
`display` makes, when their `content` is a list (`normal` is `none`
for them); an img or a form control but a button has none, as in
Blink. Their text is a run with no node, so a click on it lands on the
element; their boxes have the element as their element, marked as the
pseudo-element's. In a flex or grid container they're items.

Their text is worked out before the box tree is built, by a walk of
the flat tree in order (CSS Lists 3 section 4), skipping what has
`display: none`, which counts nothing:

- Each element, then its `::before`, then its children, then its
  `::after`, applies `counter-reset`, then `counter-increment`, then
  `counter-set`; a list item increments `list-item` unless it says
  what to do with it.
- A reset makes a counter for the rest of its parent's children and
  their descendants, replacing one a previous sibling made but nested
  in one from an ancestor (section 4.4); a counter used with none in
  scope is made at 0.
- `counter()` is the innermost counter's value, `counters()` every one
  in scope joined by its string, each in a `list-style-type` style,
  `decimal` by default, the alphabetic and roman ones falling back to
  decimal out of their range; `attr()` is the attribute's value, or
  nothing.

The texts are kept between builds; an element whose text changed has
its boxes rebuilt.

### Replaced elements

An `img` showing its image, or still loading it, is a replaced
element (`layout/replaced.cpp`): it has no children, and its size
comes from its own (CSS 2.1 sections 10.3.2 and 10.6.2), as Blink's
`LayoutImage`:

- **Natural size:** the decoded image's, in pixels, and its ratio;
  while it loads, 0 by 0 with no ratio.
- **Preferred ratio** (Box Sizing 4): `aspect-ratio`'s, unless it says
  `auto` and the image has one. A ratio from `aspect-ratio` alone
  holds between the boxes `box-sizing` names; with `auto`, between the
  content boxes.
- **Width and height:** each given one is used; a missing one comes
  from the other through the ratio, or else the natural size, or else
  300 by 150. With neither, the natural size, or, with a ratio but no
  size, the containing block's width.
- **Min and max:** with both missing, section 10.4's table, keeping
  the ratio where the constraints allow; otherwise each is clamped.
- **Margins:** a block-level one's are solved round its width, so
  `margin: auto` centres it; an inline one's `auto` margins are 0.
- **Intrinsic widths**, for flex, grid and tables: its used width
  with percentages as `auto`. A percentage `width` or `max-width`
  makes its min-content width 0 (CSS Sizing 3's compressible boxes).

`aspect-ratio` on other boxes: with `height: auto`, the height comes
from the width, kept at least as tall as the content when `min-height`
is `auto` and `overflow` is `visible` (Box Sizing 4's automatic
minimum).

An `img` with integer `width` and `height` attributes gets
`aspect-ratio: auto w / h` as a presentational hint, as HTML's
"maps to the aspect-ratio property" says, so it keeps its shape
before the image arrives.

### Positioning

CSS Positioned Layout 3, in `layout/positioned.cpp`, after normal flow:
boxes are visited in tree order, so a containing block is placed before
what's in it.

- **In the box tree:** an absolutely or fixed positioned element is a
  block box of its own (no decorations reach into it). Among inline
  content it's an inline item taking no room, which splits nothing, as
  Blink's out-of-flow `InlineItem`; among blocks it's a child that
  normal flow skips. In a flex or grid container it's no item.
- **Static position** (section 3.5.3), set by its parent's layout and
  kept in the layout cache with it: among blocks, where its top margin
  edge would be; on a line, where it is on that line, after a space
  waiting there; below the line instead, at its start, if it was
  block-level before blockifying and the line has something on it, as
  Blink places it; in a flex or grid container, its content box's
  corner.
- **Containing block** (section 2.1): for `fixed`, the viewport; for
  `absolute`, the padding box of the nearest positioned ancestor, which
  for an inline element is round all its pieces, else the initial
  containing block, the viewport's size at the page's top.
- **Absolute and fixed layout** (section 4, with self-alignment always
  `normal`, which gives CSS 2.1 sections 10.3.7 and 10.6.4's results):
  an auto inset with an auto one opposite takes the static position, an
  auto one opposite a given one 0. Its width is its own; else, if both
  insets are given, what's between them less its margins; else
  fit-content in what's left of the containing block after the start
  inset. Its height is its own, or between the two insets if both are
  given, or its content's. Replaced elements and tables always size
  themselves. Auto margins share what's left between two given insets,
  across the line the start one taking none if that's negative; with an
  auto inset, auto margins are 0. It's placed against the start inset
  if given, else the end one, else its static position. It's laid out
  with `layout_block`, as a new formatting context, so it's cached as
  any box is.
- **Relative** (section 3.3): moved by its insets, `left` over `right`
  and `top` over `bottom`, percentages of its parent's content box;
  the move is kept apart from its position (`offset_x`, `offset_y`), so
  the layout cache's positions stay true.
- **Sticky** (section 3.4): against the nearest scroll container's
  padding box, or the viewport. Each axis with an inset is moved by as
  little as keeps the border box inside the scrollport less its insets,
  but no further than keeps its margin box inside its parent's content
  box; a box too tall to fit keeps only its start inset. The window
  only scrolls up and down, and other scroll containers are never
  scrolled here, so every offset but a vertical one against the
  viewport is known at layout. That one is drawn by the window (under
  "Paint and the window").
- **Scrollable height:** the bottom of every box that isn't fixed or
  inside one that clips, positioned ones included.

### SVG

An outermost `<svg>` (one whose parent isn't SVG) is a replaced
element, as Blink's `LayoutSVGRoot` is, laid out as an img is
(`layout/svg.cpp`, `layout/replaced.cpp`): it has no natural size here,
its `width` and `height` attributes being presentation attributes for
CSS's (a number alone in pixels), and its `viewBox` gives its natural
ratio. Its descendants make no CSS boxes; its box keeps its `rect` and
`line` elements in order, through `g`, `a` and nested `svg` elements
(drawn as groups only), with their styles.

- **Painting** (SVG 2 sections 8.2, 10 and 13): in its content box,
  clipped to it, through its `viewBox`'s transform: scaled to the box,
  the same both ways unless `preserveAspectRatio` is `none`, keeping it
  all in view (`meet`) or covering the box (`slice`), and placed by its
  alignment; with no `viewBox`, user units are pixels from the content
  box's corner. A `viewBox` of zero size draws nothing; one with a
  negative size is ignored.
- **Shapes:** a `rect`'s `x`, `y`, `width`, `height`, `rx` and `ry`
  attributes, numbers or pixels or percentages of the viewport (the
  `viewBox`'s size, or the content box's); one of zero or negative size
  isn't drawn; `rx` and `ry` copy each other when one is given, each at
  most half its side. A `line`'s `x1`, `y1`, `x2` and `y2`.
- **Paint:** `fill` (initially black) and `stroke` (initially `none`),
  `none`, a colour or `currentcolor`, a `url()` paint server being its
  fallback or `none`; `stroke-width` (a length, a number of user units,
  or a percentage of the viewport's normalised diagonal), and
  `fill-opacity` and `stroke-opacity`, all inherited. The presentation
  attributes `fill`, `stroke`, `stroke-width`, `fill-opacity` and
  `stroke-opacity` are author-level hints of no specificity, so any
  rule beats them (section 6.6). A rect is filled, then stroked, the
  stroke centred on its edge; a line is stroked with butt ends.
- **Hit testing** (section 15.6, `visiblePainted`): the shapes, last
  drawn first, through the inverse transform: a rect's inside if it's
  filled, a rect's or line's stroke if it's stroked; so `:hover` and
  clicks reach the shape.
- **Tooltips:** an SVG element's first `title` child's text, the
  nearest such element's or HTML `title` attribute's.

Where tinybrowser does less: no other shapes, text, `transform`
attributes, gradients or patterns; geometry is the attributes only,
not CSS properties; strokes are solid, with no dashes, joins, caps
other than butt, or `vector-effect`.

### Hit testing

`layout/hit_test.cpp` finds the deepest element or text node drawn at
a point on the page, for clicks; and, in a text control's inner editor,
where the caret goes for an offset into its text, the offset nearest a
point, and the rectangles a selection covers.

### Where tinybrowser does less

- No floats: a floated element is laid out in normal flow.
- `letter-spacing` goes after every character, the last on a line
  too.
- A list item's marker is numbered by its place among the list's
  items, not by the `list-item` counter, so `counter-reset` and the
  like don't change it.
- `content` has no images, quotes or `leader()`; counter styles are
  `list-style-type`'s only, with no `@counter-style`.
- No `background-repeat`, `background-origin`, `background-clip` or
  `background-attachment`: a layer always repeats in the padding box
  and paints over the border box. A `url()` image isn't drawn.
- Gradients' colours are mixed as they are, not premultiplied by their
  alpha as CSS Images 3 says, so one through transparent can darken.
- No 3D transforms; a transform isn't counted in the scrollable height
  or where the renderer takes a box's place on the page, nor in
  sticky boxes' offsets.
- Table cells draw no `box-shadow`.
- Only `inset()` for `clip-path`, and it clips hit testing to its
  rectangle without its rounded corners.
- `justify-self` and `align-self` don't apply to absolutely positioned
  boxes; Chrome's do (CSS Positioned Layout 3 section 4.3).
- An absolutely positioned child of a flex container starts at the
  content box's corner, where Flexbox 1 section 4.1 places it as if it
  were the only item; one of a grid container ignores its grid
  placement (CSS Grid 1 section 9).
- An inline element with `position: relative` isn't moved, though it's
  still a containing block.
- Where the renderer needs a box's place on the page (mouse events'
  `offsetX`, the select drop-down, the validation bubble, lazy
  loading, scrolling into view), a fixed or sticky box is taken as if
  the page weren't scrolled.
- No `srcset`, `sizes` or `<picture>`: an image has one source, at
  1x.
- `vertical-align` applies only to table cells; inline boxes all sit
  on the baseline.

## Paint and the window

`paint/` walks the laid-out box tree and makes the display list
(`paint/display_list.h`), in CSS 2.1 Appendix E's painting order.

Stacking contexts (`layout/stacking.cpp`, which hit testing shares):
the root; a box with `opacity` below 1 (CSS Color 4), painted at stack
level 0; a `fixed` or `sticky` box (CSS Positioned Layout 3 section
2.2); a `relative` or `absolute` box with a `z-index`; and a flex or
grid item with a `z-index`, even unpositioned. A layer is a box painted
by its stacking context rather than in flow: one that's positioned, or
a stacking context. A positioned box with `z-index: auto` is painted as
if it made one, but what's positioned in it belongs to the context it's
in.

A stacking context paints its own background and border, then its
layers below 0, then what's in flow in it, in Blink's three phases
across it all: block backgrounds and borders, then what's inline
(text, inline boxes' backgrounds, replaced content, controls, list
markers), then outlines; then its layers at 0 or `auto`, in tree order,
then those above. Inline-blocks and the like, and flex and grid items,
are painted whole where they are in the inline phase, as if they made
stacking contexts. A layer is clipped by the boxes that clip on its
chain of containing blocks up to its context, so an absolute box whose
containing block is outside a box with `overflow: hidden` isn't
clipped by it (CSS 2.1 section 11.1.1). Its commands:

- Backgrounds, with rounded corners: a box's outer shadows, its
  colour, its image layers from the bottom, its inset shadows, then
  its border (CSS Backgrounds 3).
- Shadows (section 6.1): a shadow of the border box, grown or shrunk by
  the spread, its radii with it, blurred as a Gaussian of half the blur
  radius; outside the border box, or for an inset one inside the
  padding box. The window draws it with CoreGraphics' shadow, whose
  blur is CSS's radius, as WebKit passes it.
- Gradients (CSS Images 3 section 3.1): each background layer's tile
  is sized in the padding box (`auto` fills it, there being no natural
  size; `cover` and `contain` too; a percentage is of it), placed by
  its position (a percentage of the room left, or a length, from the
  left or top, or the right or bottom), and tiled over the border box,
  as `background-repeat`'s initial `repeat` does. The gradient line
  runs through the tile's centre at its angle, or perpendicular to the
  diagonal for a corner, as long as `|W sin A| + |H cos A|`. Its stops
  are fixed up as section 3.4.3 says; a hint becomes stops along CSS
  Images 4's curve; a repeating one is repeated along the line, or
  the colour of its first stop if it repeats over nothing. The window
  draws each tile with a CoreGraphics gradient.
- Transforms (CSS Transforms 1): a box with one is a stacking
  context, drawn in a transform group whose matrix is its functions
  applied left to right about its `transform-origin` (of the border
  box); it's the containing block of absolute and fixed boxes in it,
  and a fixed one in it moves with it, not the window. Hit testing
  takes the point through the inverse. Inline boxes aren't boxes here,
  so aren't transformed.
- `clip-path: inset()` (CSS Masking 1, CSS Shapes 1 section 3.1): a
  stacking context, clipped to its border box inset by the four
  lengths, percentages of the border box's size, with the rounded
  corners `round` gives; nothing outside it is hit.
- Borders: solid, dashed, dotted and double; `groove`, `ridge`,
  `inset` and `outset` are drawn solid.
- Text, at a point, in a font and colour, with `letter-spacing`
  after each character, as CoreText's kern puts it; list markers and
  text decorations, an underline at `text-underline-offset` below the
  baseline if it's not `auto`.
- Opacity groups, around an element with `opacity` below 1.
- Clips, for `overflow`, with rounded corners for an image inside a
  `border-radius`.
- Form controls: checkboxes, radios and the select arrow, and focus
  rings.

- Images, scaled into a rectangle, and the broken-image icon (below).
- Fixed groups, round a fixed box's stacking context, and sticky
  groups, round a sticky box's whose vertical offset is against the
  viewport, with what the window needs to work it out.

Tables add their own order: the table's background and border are
drawn around the grid, not the captions (5.3.1). Each cell draws,
beneath its own background, those of its column group, column, row
group and row, each placed as if it were the whole group's (5.3.2);
anonymous cells from the fixup draw no background. Cells paint in
document order.

`platform/` is the only Objective-C++: an `NSApplication` with its
menus, an `NSWindow` with the URL box in a toolbar along the top, and
below it a view that draws the display list with CoreGraphics and
CoreText (`platform/draw.mm`). It measures text with CoreText too
(`platform/text.mm`), in the renderer. It knows nothing of HTML; the
rest talks to it through `platform/platform.h`: run the window, set
its title and URL, redraw, scroll, schedule work on the main queue,
the clipboard, and dialogs. The browser implements
`platform::WindowClient`, the interface the window calls with its
size, input, scrolling, Back, Reload and a typed URL.

- Scrolling: the scroll wheel and trackpad move the page, kept between
  the top and the page's scrollable height.
- Fixed and sticky groups are placed by the window as it draws, from
  its own scroll position, as Chrome's compositor places them, so they
  never lag the scroll: a fixed group is moved back by the scroll, and
  a sticky one by its offset for the scrollport the window shows. Hit
  testing does the same, with the scroll position the renderer was
  last told.
- The window is redrawn when a frame comes, scrolled to the top for a
  new document.

## Images

An `img` is an `images::ImageElement` (`images/image_element.h`),
which keeps its current request, as Blink's `HTMLImageElement` and
`ImageLoader` keep it.

### Loading

HTML's "update the image data" (`bindings/images.cpp`) runs when the
element is made with `src`, or when `src`, `crossorigin` or
`referrerpolicy` change:

- **No `src`:** unavailable, with no event.
- **An empty or bad URL:** broken, and `error` fires in a task.
- **The URL it already shows:** used again without fetching, and
  `load` fires in a task.
- **`loading="lazy"`:** it waits, until layout finds it within 3000px
  of the viewport (Blink's margin when the connection's type is
  unknown), checked after each layout and scroll. Setting `loading`
  to anything else while it waits loads it at once.
- **Otherwise** a task fetches it, so a script that sets `src` twice
  in a row only fetches the last. The request's destination is
  `image`, its mode and credentials from `crossorigin` (under "The
  network"). A no-cors image from another origin is still shown, as
  Chrome shows it; only scripts get opaque replies.

Each update counts up a generation, so a reply to an older one is
dropped. The reply's body is decoded with ImageIO in the renderer
(`platform/image.mm`): PNG, JPEG, GIF, WebP, HEIC and the rest macOS
reads, with EXIF orientation applied, as Chrome applies it, into sRGB
premultiplied RGBA. An animated GIF is decoded whole: each frame,
composited by ImageIO, with ImageIO's clamped delay (10ms or less is
100ms), and how many times it plays, which ImageIO gives as Chromium's
`cc` counts them: once with no loop extension, N+1 times for a loop
count of N, forever for 0. If it
decodes, the image is available and `load` fires; if not, or the
fetch fails, it's broken and `error` fires.

`decode()` resolves once the image is available, and rejects with an
`EncodingError` if it's broken.

The scripts see `src`, `alt`, `crossOrigin`, `width` and `height`
(the laid-out content box, else the attribute, else the natural size),
`naturalWidth`, `naturalHeight`, `complete`, `currentSrc`, `decoding`
and `loading`.

### States

The current request is unavailable, available (holding the decoded
image) or broken, a `std::variant`; a whole reply is read at once, so
there's no partially available state. Alongside, what's pending: a
fetch, a lazy wait, or nothing.

It shows as an image (a replaced box, under "Layout") while it's
available or anything is pending, as Blink's
`ImageIsPotentiallyAvailable` decides; otherwise as its fallback.

### The fallback

A broken or unavailable `img` shows the boxes Blink's alt-text shadow
tree makes: a 16×16 broken-image icon, then the `alt` text. An inline
`img` is laid out as an `inline-block`.

- **With a size of its own and no `alt`** (or in quirks mode), as
  Blink's `TreatImageAsReplaced`: it keeps that size, `overflow:
  hidden`, with a 1px silver border and 1px padding. Smaller than 18px
  either way, the border and icon go.
- **Otherwise** it's as big as its contents, its `width`, `height` and
  `aspect-ratio` ignored. The icon shows unless the image represents
  nothing (HTML: `src` set and `alt` empty, or no `src` and no `alt`).

The icon is tinybrowser's own drawing: a page with a folded corner.

### Paint

The image is drawn into the content box, by `object-fit` (CSS Images
3): `fill` stretches it; `contain`, `cover`, `none` and `scale-down`
keep its ratio and centre it. It's clipped to the content box, with
its corners rounded by `border-radius` less the border and padding.
The pixels go to the browser once per image, under "Frames and
input".

### Animated GIFs

Each frame is its own image, with its own id, sent to the browser when
first drawn. An `img` keeps the frame it shows and when it started
playing, from the first layout after it's available. On the renderer's
frame clock (under "Animations and transitions"), each animated image
moves to the frame its elapsed time falls in, its frames' delays added
up and repeated as many times as it plays, then stays on its last; the
next tick comes when the soonest next frame is due, and only paint
runs again.

### Where tinybrowser does less

- No `Image()` constructor, `srcset`, `sizes`, `<picture>`, image
  maps or `usemap`.
- The whole reply is decoded at once; no progressive drawing.
- Only GIFs animate; animated PNG and WebP show their first frame.
- An animated image plays from when it's first laid out, each element
  on its own, and keeps playing off screen.
- No `referrerpolicy` effect: tinybrowser sends no `Referer`.

## Updating the page

After a change, tinybrowser redoes only what the change touched, as
Blink does: style for the elements it can affect, boxes under them,
and layout for those boxes and their ancestors. A frame with nothing
changed does no style or layout work.

### Marking style dirty

Each node carries Blink's style flags (`dom/node.h`): whether it needs
its own style recomputed (`Local`) or its whole subtree's (`Subtree`),
Blink's `StyleChangeType`, and whether a descendant does
(`child_needs_style_recalc`), set up the flat tree (a shadow root's
children mark its host). A document's changes reach its style engine
(`css/style_engine.cpp`) through `dom::ChangeObserver`, as Blink's
elements call `StyleEngine`:

- **Attributes:** a `class` change looks up the invalidation sets of
  each class added or removed; an `id` change those of the old and new
  id; any other attribute those of its name. The element itself is
  always restyled, which covers `style` and presentational hints.
- **Inserting a node** marks it `Local`, as Blink's
  `SetStyleChangeOnInsertion`; elements without a style yet are styled
  as their parent's recalc reaches them. One that had a style before
  (moved back into the tree) is marked `Subtree`.
- **Inserting or removing a child** of an element whose children were
  matched against structural pseudo-classes (`:first-child`,
  `:nth-child()` and the rest) or sibling combinators restyles all its
  children's subtrees, where Blink restyles only the siblings affected;
  an element matched against `:empty` is restyled itself.
- **Pseudo-class states** (`:focus`, `:focus-visible`,
  `:focus-within`, `:checked`, `:disabled`, `:enabled`,
  `:placeholder-shown`, `:required`, `:optional`, `:read-only`,
  `:read-write`, `:valid`, `:invalid`, `:user-valid`,
  `:user-invalid`, `:link` and `:any-link`) are compared with their
  last values at each update, for the kinds the style sheets use, and
  each change looks up that pseudo-class's invalidation sets. Blink
  instead calls `PseudoStateChanged` wherever a state changes.
- **New style sheets** restyle the whole document, where Blink
  restyles only what the rules that changed reach.
- **A new viewport size or Reduce motion setting** re-evaluates every
  `@media` list, each one's last result kept. If one now matches
  differently, the whole document is restyled, where Blink restyles
  only what the rules under it reach; otherwise only the elements
  whose styles, or `::before` or `::after` styles, used `vw`, `vh` or
  the like, which computing marks (`has_viewport_units`, as Blink's
  `HasViewportUnits`).
- **`:has()`:** matching notes each element a `:has()` was tested on,
  as Blink's `AffectedBySubjectHas` and `AffectedByNonSubjectHas` flags
  do. Any attribute change, child inserted or removed, or change of a
  pseudo-class state a `:has()` argument tests, at a node, restyles
  with its subtree each noted element that could have reached it: an
  ancestor, or an earlier sibling of one, and the noted children of a
  parent whose children changed; and, if a `:has()` is followed by a
  sibling combinator, their later siblings too. Blink instead looks up
  `:has()` invalidation sets keyed by the changed feature, and restyles
  only the elements they name.

### Invalidation sets

As Blink's `RuleFeatureSet`, the style sheets' selectors are read once
into invalidation sets, keyed by class, id, attribute name and
pseudo-class. For a selector, rightmost compound first:

- A feature in the subject compound invalidates the element itself.
- A feature in a compound further left, joined by descendant or child
  combinators, invalidates the descendants that have one of the
  subject's classes, ids, attributes or tag names; if the subject has
  none, the whole subtree.
- A feature in a compound followed by `+` or `~` invalidates the
  following siblings, and their subtrees if a descendant or child
  combinator comes later. Blink's sibling sets also filter them by
  features and count `+`'s reach.
- Inside `:is()`, `:where()` and `:not()`, the subject compound's
  features count as the outer compound's; features further left
  invalidate the whole subtree.
- A selector with a pseudo-element invalidates the whole subtree,
  which holds the shadow tree it styles.

Invalidations are applied as they're scheduled: an element is marked
`Local`, or `Subtree`, and descendant sets walk its subtree marking the
elements that match one of their features.

### Recomputing styles

The style engine keeps every element's computed style between updates.
Recalc walks down from the root, following the flags, as Blink's
`RecalcStyle`:

- An element is restyled if it's marked, its parent asks, or it has no
  style yet: its rules matched and cascaded afresh.
- The new style is compared with the old, as Blink's
  `ComputeDifference`. Equal, nothing more happens. Otherwise it
  replaces the old in place, so boxes' pointers to it stay good; its
  box is marked for rebuilding; and its children are restyled too if
  any inherited property or custom property changed (Blink's
  `kInherited`). The root's `font-size` changing restyles everything,
  for `rem`.
- `Subtree` restyles every descendant.

Custom properties are shared between an element and its parent until
it declares one of its own, as Blink's `StyleInheritedVariables` are,
so a page's `:root` variables aren't copied into every element.

### Keeping the box tree

Each node also carries Blink's layout-tree flags: whether its boxes must
be rebuilt (`needs_reattach`, Blink's `NeedsReattachLayoutTree`) and
whether a descendant's must (`child_needs_reattach`). They're set when
an element's style changes, an attribute changes (form controls read
some, such as an input's `size`), its children change, a child text
node's data changes, or an image's state changes.

The box tree is then built again, but an element whose flags are both
clear keeps its old box and everything in it, if it's in the same
place: the same text decorations and link from its ancestors and, for
a list item, the same number. So a change rebuilds the boxes of the
elements it marked and of their ancestors, around kept boxes for
everything else. Blink keeps its ancestors' `LayoutObject`s and marks
them for layout; here they're new boxes, which need layout anyway.
Inside a table, nothing is kept unless the whole table is.

### The layout cache

A kept box keeps its layout results, as LayoutNG's `LayoutResult`
cache does. `layout_block` looks up the box's results by its inputs:
the containing block's width and height, whether it starts a new
formatting context, and any size its parent decided. Blink compares
its `ConstraintSpace`; it also has a separate measure slot, used by
flex and grid's measuring passes:

- **The same inputs as its current layout:** nothing is done, and its
  margins are returned.
- **The same inputs as an earlier one:** that result is put back: its
  own size, edges, lines and marker, its children's positions, and
  each child put back to the inputs it was laid out with, from its own
  cache.
- **Otherwise** it's laid out, and the result kept, up to four per
  box, so grid and flex's measuring and final passes each hit.

A new box has no results, so it's laid out. Table cells and the boxes
inside a table are laid out by the table itself, which moves their
contents after, so they're never cached; a table keeps only its
current result. Each box's intrinsic widths are kept too, as Blink's
`MinMaxSizesCache`.

### Positions

A box's position is relative to the box that placed it: its parent,
the block whose line holds it, or a table's grid box for a column. Its
lines, text and markers are relative to it. So a kept box keeps its
position inside, and moving it moves everything in it. Painting and
hit testing add up the offsets on the way down, as Blink's fragments
are painted at an accumulated offset; a box's page position is its own
plus its ancestors'.

### Where tinybrowser does less

- No paint-only changes: a style change rebuilds the element's box
  even when only a colour changed, where Blink's `StyleDifference`
  only repaints.
- The display list is made afresh each frame, where Blink repaints
  only what changed.

## Forms and editing

Form controls you can click, type in and submit, following the HTML
spec's forms sections, with each control built as Blink builds it. The
elements and their state are in `forms/`, typing in a text control in
`editing/`, as Blink's `core/html/forms/` and `core/editing/` are.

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
Changing a control's attributes or children from a script then runs
the spec's steps for it: a new `type` rebuilds its shadow tree, and
`value` and `checked` attributes count until the dirty flags are set.

### Shadow trees

Blink's trees, which tinybrowser makes the same way:

| Control | Its shadow tree |
|---|---|
| Text fields (text, search, tel, url, email, password, number) | a placeholder `div` (when it has `placeholder`), then the inner editor, a `div` holding the value as one text node |
| `textarea` | the same |
| submit, reset and button inputs | a text node: the value, or "Submit" or "Reset" (Chrome's default labels) |
| `select` | an inner `div` holding the selected option's label |
| checkbox and radio | none: they're drawn by the theme |

A `<button>` has no shadow tree; its children show as usual. A text
node in a control's tree is updated in place when its value changes.

### Styles

- **Pseudo-elements:** `::placeholder` (and Blink's old name for it,
  `::-webkit-input-placeholder`) matches the placeholder `div` of an
  element the rest of the selector matches. Blink styles the inner
  editor and the select's inner `div` from C++; tinybrowser writes
  those styles in `css/html.css` instead, under pseudo-element names
  of its own (`::-internal-inner-editor`, `::-internal-menu-list-inner`)
  that only the default style sheet uses.
- **Properties:** `outline` for focus rings; `overflow`, for a
  textarea's scrolling; and Blink's `-webkit-text-security` (`none` or
  `disc`), which draws each character as a bullet, for password
  fields.
- **The default style sheet** has Chrome's `html.css` rules for the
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

A checkbox or radio with `appearance: auto` has its padding, border
and corner radii reset after the cascade, as Blink's
`LayoutTheme::AdjustCheckboxStyle` and `AdjustRadioStyle` do, so the
page's input padding and borders don't frame it.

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

Which elements can take focus, and where Tab and `autofocus` send it,
are in `renderer/focus.cpp`; moving focus and firing its events are
`RendererImpl`'s.

- **What can be focused:** as the HTML spec lists it: `a` with `href`,
  `button`, `input` that isn't hidden, `select`, `textarea`, and any
  element with a `tabindex`, unless it's disabled or not shown.
- **Clicking** focuses the nearest focusable element at that point,
  or, with none, leaves nothing focused.
- **Tab and Shift-Tab** go through the sequential focus order: elements
  with a positive `tabindex` first, by value, then those with `0` or
  none, in tree order; a negative `tabindex` is skipped. Past either
  end, focus goes round to the other end. Tabbing into a text control
  selects its text, as macOS fields do.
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
The browser sends each on to the renderer (`InsertText`, `Command`).
Typing into the focused text control:

- **Selection:** a start and an end in the value, and which end moves.
  The caret is a selection whose ends are the same. Positions are code
  points.
- **Commands:** inserting text (replacing the selection);
  `deleteBackward:` and `deleteForward:`, and by word and to the
  line's start; moving left, right, up and down; by word with ⌥ and to
  the line's or the text's ends with ⌘; each moving the selection's end
  with Shift; `selectAll:`; and `cut:`, `copy:` and `paste:` with the
  system clipboard, as plain text, through the browser. In a
  single-line field, up and down go to the start and end, as macOS
  fields do; in a number field they step the value by `step`, as Blink
  does.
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

In `renderer/select_popup.cpp`. Clicking a select, or Space or Enter
while it's focused, opens a list of its options, painted by the
renderer over the page under the select (above it if there's no room
below), each disabled option greyed and each `optgroup`'s label in
bold. Moving the pointer or the arrow keys highlight an option, and a
click or Enter chooses it; Escape or a click outside closes the list.
While it's closed, the arrow keys change the selected option directly.

### Validation

Constraint validation as the HTML spec defines it (`forms/validation.cpp`),
for each control that isn't barred (hidden inputs, reset and plain
buttons, disabled controls, read-only text controls, and anything in a
`datalist`):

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
- **customError:** from `setCustomValidity()`.

Submitting a form validates it interactively: each invalid control
gets an `invalid` event, and the first whose event isn't cancelled is
focused, scrolled into view, and given a bubble under it
(`renderer/validation_bubble.cpp`, painted by the renderer) with
Chrome's message for its first failing state, such as "Please fill out
this field." or "Please include an '@' in the email address. 'shop' is
missing an '@'."; the bubble goes at the next click or key. Submitting
marks every control's user validity, as does leaving a control after
editing it, which is when `:user-invalid` starts to match.

### Submitting

The HTML spec's form submission algorithm (`forms/submit.cpp` and the
renderer):

1. Validate the form, unless it has `novalidate` or the submit button
   has `formnovalidate`; then fire `submit` (cancellable, with its
   `submitter`). `form.submit()` skips both.
2. Construct the entry list, in tree order: skip controls that are
   disabled, buttons that aren't the submitter, unchecked checkboxes
   and radios, and controls without a `name`; a checkbox or radio
   without `value` sends `on`; a select sends each selected option; a
   control with `dirname` adds its direction, `ltr`. `formdata` fires.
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
   aren't loaded.
5. Navigate to it, as following a link does. A POST adds
   `Content-Type` and, as Fetch says for a request that isn't a GET or
   HEAD, `Origin`.

Implicit submission, from Enter in a text field: the form's default
button (its first submit button) is clicked if it isn't disabled; with
no submit button, the form is submitted if it has at most one field
that blocks implicit submission (a text-like input).

Resetting a form fires `reset`, then runs each control's reset
algorithm: values back to their attributes, checkedness to `checked`,
options to `selected`, and the dirty flags and user validity cleared.

### Where tinybrowser does less than Blink and the spec

- No spin buttons on number fields and no clear button on search
  fields; the arrow keys still step a number field.
- A select with `multiple` or a `size` above 1 is drawn as a drop-down
  too, choosing one option at a time; list boxes wait.
- `pattern` isn't checked: there's no patternMismatch.
- No input methods beyond dead keys (no marked text), no undo, no drag
  and drop, and the caret moves by code point, not grapheme cluster.
- No textarea resize handle, no `appearance`, `accent-color`,
  `caret-color` or `field-sizing`, and no autofill or spellchecking.
- Arrow keys don't move between the radios of a group.

## Dialogs

`<dialog>` (HTML 4.11.4): its state is `dialog::DialogElement`'s, and
its methods, which fire events and move focus, are in
`bindings/dialogs.cpp`.

- **`show()`:** returns if it's open and not modal, throws
  `InvalidStateError` if it's open as a modal; else adds `open`, keeps
  the focused element as the one to go back to, and runs the dialog
  focusing steps: the dialog if it has `autofocus`, else its focus
  delegate (the first focusable element in it, one with `autofocus`
  first), else the dialog, if it can take focus.
- **`showModal()`:** returns if it's already open as a modal; throws
  `InvalidStateError` if it's open otherwise or isn't in a document;
  else adds `open`, makes it modal, adds it to the top layer, and
  focuses as `show()` does.
- **`close(result)`:** if it's open, removes `open`, takes it out of
  the top layer, sets `returnValue` to `result` if given, puts focus
  back where it was if focus was in it or it was modal, and queues a
  task to fire `close` at it.
- **Removed from the document:** out of the top layer at once, and no
  longer modal. Removing `open` by hand closes nothing, as the spec
  says.
- **`returnValue`**, a string, and `open`, reflecting the attribute.

The top layer (CSS Positioned Layout 4 section 3) is the document's
list of modal dialogs, the last on top. An element in it is positioned
whatever it says (`absolute` unless it's `fixed`), and its containing
block is the viewport for `fixed`, else the initial containing block,
with its static position at the corner. Its boxes are built not where
it is in the tree but at the end of the root box's children, each
after its `::backdrop`'s, as Blink's top-layer `LayoutObject`s are the
`LayoutView`'s; both are painted as stacking contexts after the root's,
in order, and hit first. `::backdrop` is fixed and covers the viewport
(`inset: 0`); its style inherits from its dialog's, and a click on it
lands on its dialog. Neither is built if the dialog or an
ancestor has `display: none`.

The dialog styles are the HTML spec's (15.3.3), their logical insets
written as their physical ones: absolute, between `left: 0` and
`right: 0`, `fit-content` wide and tall with `margin: auto`, so it's
centred across, with a border and `1em` of padding in `Canvas` and
`CanvasText`; a modal one fixed, between `top: 0` and `bottom: 0` too,
so centred both ways, at most the viewport less `6px` and `2em`, with
`overflow: auto`; and its backdrop black at a tenth.

**Inert** (HTML 6.3): a document whose top layer holds a dialog is
blocked by the topmost, and every node but it and its flat-tree
descendants is inert: it can't take focus, so Tab skips it, and hit
testing stops at the blocking dialog's backdrop.

**Escape** (HTML 6.10): a keydown of Escape that isn't cancelled is a
close request. It goes to the topmost modal dialog's close watcher,
the only one enabled (a non-modal dialog's `closedby` state is None):
`cancel` is fired at it, cancellable only if the page has
history-action activation (a click or key press, Escape aside, since
it last used one), and if it isn't cancelled the dialog closes. A
cancelled one uses the activation up. A close request while `cancel`
is being fired does nothing.

### Where tinybrowser does less

- No `beforetoggle` or `toggle` events, no `requestClose()`, no
  `closedby` attribute, and no popovers; nor the `oncancel` and
  `onclose` handler attributes (`addEventListener` works).
- Only modal dialogs go in the top layer: no fullscreen.

## Files and drag and drop

### File inputs

`<input type=file>` (HTML 4.10.5.1.18):

- **Its look:** as Blink's `FileInputType`, a shadow tree of a button
  ("Choose File", or "Choose Files" with `multiple`) and a label: "No
  file chosen" ("No files chosen"), the one file's name, or how many.
- **Activation:** a click, or its label's, shows the browser's picker,
  if the page has had a user activation in the last 5 seconds
  (transient activation, as long as Chrome's `kActivationLifespan`). The renderer sends
  `ChooseFiles` with `multiple` and `accept`'s tokens; the browser shows
  an open panel as a sheet, limited to the types macOS knows for them
  (a MIME type, `image/*`, `audio/*`, `video/*`, or an extension), reads
  each file chosen, registers its bytes as a blob the renderer owns
  (its MIME type from its extension), and replies with each one's id,
  name, type, size and modification time. A renderer never opens files.
- **Its files:** `files` is a `FileList` (File API section 5: `length`,
  `item()` and indexing) of `File`s on those blobs, the same object
  until the selection changes. A new selection fires `input`, then
  `change`, in a task. `value` is `C:\fakepath\` and the first name;
  setting it to the empty string empties the list, and to anything else
  throws `InvalidStateError`. Resetting the form empties it too.

### Drag and drop

HTML 6.11's model, with macOS's drag session carrying the drag, as
Chrome's renderer hands a drag to its browser:

- **Starting:** a press on an element, or in one, whose `draggable` is
  true (the attribute's `true`, or with no such value an img or a link
  with an `href`), then the pointer moving 3px across or down from it,
  Blink's threshold on macOS (`kDragThresholdX` and `Y`). `dragstart` fires at that element with a `DataTransfer` in
  read/write mode, holding the image's or link's URL as `text/uri-list`.
  Cancelled, nothing is dragged. Otherwise the press makes no click,
  and the renderer paints the element (or the one `setDragImage()`
  named) alone and sends `StartDrag` with that display list, where it
  sits, and the operations `effectAllowed` allows. The browser draws
  the list into an image, at three quarters opacity as Blink's drag
  images are (`kDragImageAlpha`), and starts a drag session from the last mouse event.
- **Over the page,** for the page's own drag or one from elsewhere, the
  window sends `DragOver` at each move. The renderer fires `drag` at
  its own drag's source (cancelling it ends the drag); then, if the
  element under the pointer changed, `dragenter` at it, which becomes
  the target if that's cancelled, else the body does (after a
  `dragenter` of its own); `dragleave` at the last target; then
  `dragover` at the target. Its `dropEffect` starts from
  `effectAllowed`; if it's cancelled, the operation is its
  `dropEffect` where `effectAllowed` allows it, else none. macOS needs
  an answer at once, so the window gives the last one the page sent,
  as Chrome does.
- **The drop:** with files from Finder, which the browser reads and
  registers as blobs as for a picker, `drop` fires at the target if
  the operation isn't none, with the `DataTransfer` read-only and its
  `files` theirs; cancelled, the page took it. Otherwise `dragleave`.
  Then, for the page's own drag, `dragend` at its source when the
  session ends.
- **`DataTransfer`:** `dropEffect`, `effectAllowed` (settable in
  `dragstart`), `types` (each text item's type, and `Files` when there
  are files), `getData`, `setData` and `clearData` (formats lowercased,
  `text` as `text/plain` and `url` as `text/uri-list`), `files`, and
  `setDragImage()`. In the events other than `dragstart` and `drop` it's
  protected: its types show but `getData` gives nothing and `files` is
  empty. `DragEvent` carries it.

### Where tinybrowser does less

- No dragging of selected text, and no drops into text controls.
- No `DataTransferItemList` (`items`), and only text and files in a
  drag; a drag from elsewhere offers only its files.
- A form doesn't send its file inputs' files; the shop uploads them
  itself.
- No `showPicker()`, and no `cancel` event when the picker is
  dismissed.

## The JavaScript engine

The engine in `js/`, which knows nothing of the browser, as V8 knows
nothing of Blink. Scripts run in strict mode, classic ones included, so
sloppy mode's quirks are left out (`with`, implicit globals,
`arguments` aliasing parameters, `this` coerced to an object).

```
source ─► parser ─► tree ─► scope analysis ─► bytecode generator ─► bytecode ─► interpreter
                                 (once per script)     (once per function, on its first call)
```

ECMAScript's own names are used throughout: completion records,
environment records, the abstract operations (`ToPrimitive`,
`OrdinaryGet`, `Call`, `Construct` and the rest) and the objects'
internal methods. Its bytecode follows V8's Ignition.

### Parsing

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
  grammar (sections 13 to 16) into a tree (`js/ast.h`), with automatic
  semicolon insertion (12.10). Arrow function parameters and
  destructuring assignment are parsed first as the expressions they
  look like, then reinterpreted, as the spec's cover grammars do.
  Early errors are reported as `SyntaxError`s where they're cheap to
  find: duplicate `let` bindings, `await` and `yield` where they can't
  be, `break` outside a loop.

### Scope analysis

When a script or module is compiled, one pass over the whole tree
(`js/scopes.cpp`) finds every scope (function, block, `catch`, `for`
with `let`, `switch`, class) and what each declares, and resolves each
name to its declaration. As every script is strict, with no `with` and
no direct `eval`, every name resolves before the code runs. A variable
then lives, as V8 decides:

- **In a register,** if no inner function uses it.
- **In a context slot,** if an inner function does. A context is a
  small heap object holding one scope's captured variables and a link
  to the context outside it; a function made by a closure keeps the
  context it was made in.
- **By name:** a script's top-level `var`, function and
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
script functions go through C++, as calls into the library do. The
native stack is checked against a limit on each call, so deep
recursion throws a `RangeError` ("Maximum call stack size exceeded",
as V8 says) instead of crashing.

### Bytecode

As Ignition's (`js/bytecode.h`, generated by `js/compiler.cpp`): a
byte stream, each instruction an opcode and its operands, most of
them registers, with the accumulator as an implicit input and output.
`a + b * 2` becomes:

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

`tinybrowser --print-bytecode URL` prints each function's bytecode as
it's compiled, in V8's `--print-bytecode` format: the function's
name, its parameter and register counts, each instruction with its
offset, bytes and operands, the constant pool and the handler table.

### Control flow

The interpreter (`js/interpreter.cpp`) is a loop that dispatches on
each opcode.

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

### Values and the heap

- A value is one of ECMAScript's types: undefined, null, a boolean, a
  number (a double), a string, a symbol or an object. Strings are
  UTF-16, as the spec defines them, so `length` and indexing count
  code units.
- Strings, symbols, objects, environments, contexts and suspended
  frames live in the engine's heap, freed by a mark-and-sweep
  collector. It runs only between the event loop's tasks, after
  enough has been allocated. Its roots are what code holding values
  outside the heap registers: the page's realm, microtasks, timers and
  modules, and what the bindings hold (wrappers and event listeners);
  the interpreter's running frames; every function's constants; and
  lists of values the interpreter is building.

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

- A generator's frame lives in its generator object. `SuspendGenerator`
  saves the program counter and returns to whoever resumed it;
  resuming carries on at the `ResumeGenerator` after it, with how it
  was resumed (next, throw or return) for the bytecode to act on.
- `await` suspends the same way; the promise's reaction resumes the
  frame as a job.
- `yield*` is a loop in bytecode, as V8 compiles it.
- A module with top-level `await` is evaluated as an async function;
  the modules after it in the graph wait for it.

### Promises and jobs

Promises as section 27.2 defines them. Their reactions are jobs the
engine hands to the host (HostEnqueuePromiseJob), which the browser
puts on its microtask queue. A rejection with no handler by the time
the microtask queue empties is reported as Chrome reports it:
"Uncaught (in promise)".

### The library

The global object's functions (`parseInt`, `parseFloat`, `isNaN`,
`isFinite`, `encodeURI(Component)`, `decodeURI(Component)`, indirect
`eval`, and `globalThis`), and the built-in objects with their
constructors and prototypes, in `js/builtins/`: `Object`, `Function`,
`Boolean`, `Symbol` (with the well-known symbols), the `Error` types,
`Number`, `Math`, `String`, `Array`, `Map`, `Set`, `WeakMap`,
`WeakSet`, `JSON`, `Promise`, `RegExp`, `Date`, the iterator
prototypes, and generators' and async functions' objects. Each method
follows its section's steps.

- Numbers become strings as Number::toString says: the shortest digits
  that read back as the same number, with an exponent past 21 digits
  or before 7 leading zeros.
- `Date` keeps a time value in milliseconds and uses the system's time
  zone through the C library. It parses the spec's date time string
  format and what `Date.prototype.toString` and `toUTCString` write.
- `Array.prototype.sort` is a stable merge sort, as the spec requires.
- `Intl.DateTimeFormat` (ECMA-402 section 11), in
  `js/builtins/intl.cpp`: the constructor follows
  CreateDateTimeFormat's steps in order, reading `localeMatcher`,
  `calendar`, `numberingSystem`, `hour12`, `hourCycle`, `timeZone`,
  the components of Table 16, `formatMatcher`, `dateStyle` and
  `timeStyle`, with its TypeErrors and RangeErrors; `format` (a getter
  of a function bound to the format, made once), `resolvedOptions`
  and `supportedLocalesOf`. A locale is the first asked for that the
  host has, else the default (LookupMatcher). The components become a
  skeleton, and the host gives the pattern CLDR's `availableFormats`
  choose for it; `dateStyle` and `timeStyle` give a pattern of their
  own. The host (`js/intl.h`) is `platform/datetime.mm`, on
  CoreFoundation's locales, time zones and `CFDateFormatter` (ICU
  underneath, as V8's is): patterns from
  `CFDateFormatterCreateDateFormatFromTemplate`, formatters cached by
  locale, zone and pattern. The default locale and time zone come from
  the browser in `SetLocale`.
- `Date`'s `toLocaleString`, `toLocaleDateString` and
  `toLocaleTimeString` make a format with what's required and defaulted
  for each (any and all, date and date, time and time) and format with
  it; `Invalid Date` for no time.

### Regular expressions

`js/regexp.cpp` parses a pattern by the spec's grammar (section 22.2)
with the `d`, `g`, `i`, `m`, `s`, `u` and `y` flags: classes, escapes,
groups (named and not), backreferences, lookahead and lookbehind, and
greedy and lazy quantifiers. It compiles the pattern to a graph of
nodes and matches with backtracking, as V8's Irregexp does; matching
gives up with an error after too many steps rather than run forever.
The `i` flag compares characters by Unicode's simple case folding,
from `js/case_folding.inc`, which `js/make_case_folding.py` writes from
Unicode's `CaseFolding.txt`, as the spec's Canonicalize uses it.

### Modules

Source text module records, as section 16.2 defines them
(`js/modules.cpp`): parsing finds the imports and exports; linking
resolves each import to the binding it names, through re-exports and
`export *`; evaluating runs each module once, its dependencies first,
in the depth-first order the spec's InnerModuleEvaluation gives.
`import()` returns a promise for the module's namespace object.
`import.meta.url` is the module's URL. The host fetches the modules
(HostLoadImportedModule).

### Where tinybrowser does less

- Strict mode only; no `with`, `eval`'s direct form runs as indirect,
  and the `Function` constructor throws rather than compile a string.
- No `Proxy`, `Reflect`, typed arrays, `ArrayBuffer`, `BigInt`,
  `WeakRef` or `Atomics`; of `Intl`, only `DateTimeFormat`, with
  just the Gregorian calendar and Latin digits, and no
  `formatToParts`, `formatRange` or `formatRangeToParts`.
- Regular expressions have no `\p{…}` property escapes and no `v`
  flag.
- Without the `u` flag, `i` matches by Unicode's simple case folding,
  as it does with `u`, rather than by upper-casing: a few characters,
  such as `ſ` and the Kelvin sign, match `s` and `k` where Chrome's
  don't.
- `WeakMap` and `WeakSet` hold their keys strongly; `normalize()`
  returns the string unchanged; `localeCompare` compares code units;
  `toLowerCase` and `toUpperCase` map one character at a time, without
  Unicode's special casings.

Where it does less than Ignition:

- No feedback vectors or inline caches: those need hidden classes,
  which tinybrowser's objects don't have.
- Dispatch is a `switch`, where Ignition's handlers are machine code
  that TurboFan generates.
- No tiering up: there's no compiler past the bytecode.
- Each function is compiled when first called, but the whole script is
  still parsed at once, where V8 preparses inner functions.

## Scripts in a page

The browser's side of scripts is in `bindings/`: the DOM's objects for
scripts, running scripts in a page, and the event loop. Each document
has a `bindings::ScriptHost` (`bindings/script_host.h`): its realm,
its `Window`, its scripts, and its event loop. It's the engine's
`js::Host`, and asks the renderer for what only the browser can do
(navigating, fetching, storage, dialogs, focus and the like) through
`bindings::BrowserHooks`, which `RendererImpl` implements.

### The bindings

Each DOM interface is written in Web IDL in `bindings/*.idl`, in a
subset: interfaces and mixins with inheritance, attributes
(`readonly`, `[Reflect]`, `[PutForwards]`), operations with optional
and variadic arguments, indexed and named getters, setters and
deleters, constructors, `iterable`, `stringifier`, `[SameObject]`,
`[LegacyUnforgeable]` for `location`, dictionaries, callback functions
and namespaces. An interface with an indexed getter gets
`Array.prototype.values` as its `Symbol.iterator`, as Web IDL 3.7.9
says, so `[...element.children]` works. `bindings/generate.py` turns
them into C++, as Blink's
bindings generator does: a prototype object per interface, chained as
the interfaces inherit; accessor properties for attributes and methods
for operations on it; and Web IDL's conversions of arguments
(`DOMString`, `boolean`, numbers, nullable and optional types,
dictionaries, callbacks). The C++ each binding calls is written by
hand.

Each node gets one wrapper object, made when a script first sees it
and kept as long as the document, so properties a script adds stay.
The global object is the `Window`.

### Running scripts

As the HTML spec's "scripting" section says, when the parser reaches
a script's end tag, or a script connects a `script` element:

- **A classic script** without `defer` or `async`: the parser pauses,
  the script is fetched if it has a `src`, run, and parsing goes on,
  so it sees the document as far as it's been parsed.
- **`defer`** classic scripts and **module scripts** (deferred unless
  `async`): fetched, and run in order once parsing ends.
- **`async`** scripts, and scripts a script inserts, run as tasks.
- **Inline module scripts** are fetched along with their imports and
  run with the deferred ones.
- `nomodule` classic scripts don't run; a `type` that isn't
  JavaScript or `module` isn't run.

A script's source is fetched through the browser with a sync `Fetch`,
so the renderer waits for it. When parsing ends: the deferred scripts
run, `DOMContentLoaded` fires at the document, then `load` at the
window, as a task. Scripts are decoded as UTF-8.

### The event loop

As the HTML spec's event loop: take a task, run it, run every
microtask, then update the rendering.

- **Where it runs:** everything in the renderer runs on its main
  dispatch queue: the channel's messages (input among them), the
  page's tasks and timers, and rendering updates.
  `platform::schedule` is `dispatch_after` on that queue.
- **Tasks:** the page's task queue holds timers, `async` scripts,
  `fetch()` requests and `load`. One is run each time the queue gets
  to it, so input can come between them. Input from the browser is
  handled as a task of its own as it arrives.
- **After each task:** a microtask checkpoint, then a rendering update
  is asked for, then the collector runs if enough has been allocated.
  Rendering updates are coalesced: one style, layout and paint for
  everything a task changed, sent as one `Frame`.
- **After each callback:** a microtask checkpoint when no script is
  left on the stack, as the HTML spec's "clean up after running
  script" says: after each event listener the browser calls, so a
  promise callback queued in a `mouseup` listener runs before the
  `click` listeners.
- **Calls that need layout:** `focus()`, a form's reset,
  `reportValidity()` and `scrollTo` lay out at once only where they
  need an answer, such as whether an element is shown or how far the
  page can scroll; sending the frame is left to the rendering
  update.
- **Timers:** `setTimeout` and `setInterval` make timer tasks (nested
  more than five deep, clamped to at least 4ms, as the spec says), and
  `queueMicrotask` adds a microtask.
- **`fetch()`** queues a task, and that task makes the sync `Fetch`
  call: the renderer waits for the reply, then the promise settles.
- **Dialogs:** `alert` and `confirm` are sync calls to the browser,
  which shows them; the renderer waits, so nothing in the page runs
  meanwhile.

### The DOM for scripts

- **Changing the tree:** the DOM spec's insert, remove, replace and
  pre-insertion checks, behind `appendChild`, `insertBefore`,
  `removeChild`, `replaceChild`, `append`, `prepend`, `before`,
  `after`, `remove` and `replaceChildren`; `textContent`; `innerHTML`,
  set with the HTML spec's fragment parsing algorithm and read with
  its serialisation algorithm; `createElement`, `createTextNode` and
  `createDocumentFragment`.
- **Finding nodes:** `getElementById`, `querySelector` and
  `querySelectorAll` (with `css/`'s selectors), `getElementsByTagName`
  and `getElementsByClassName`, `children`, `childNodes`, and the
  parent, sibling and child accessors.
- **Attributes:** `getAttribute`, `setAttribute`, `removeAttribute`,
  `hasAttribute`, `toggleAttribute`, `id`, `className`, `classList`
  (a DOMTokenList), `dataset`, and the HTML elements' reflected
  attributes (`href`, `type`, `name`, `hidden` and the rest).
- **Forms:** `value`, `checked`, `defaultValue`, `disabled`,
  `required`, `form`, `elements` (with each field also a named
  property of its form, as `form.term`), `requestSubmit()`, `submit()`,
  `reset()`, `checkValidity()`, `reportValidity()`,
  `setCustomValidity()`, `validity` and `validationMessage`;
  `select.value`, `options` and `selectedIndex`; `FormData`.
- **Events:** `addEventListener` (with `capture`, `once` and
  `passive`), `removeEventListener` and `dispatchEvent`; the DOM spec's
  dispatch, through capture, target and bubble phases, with
  `stopPropagation`, `stopImmediatePropagation` and `preventDefault`;
  `onclick`-style event handler attributes and properties; `Event`,
  `CustomEvent`, `UIEvent`, `MouseEvent`, `KeyboardEvent`,
  `FocusEvent`, `InputEvent`, `SubmitEvent`, `FormDataEvent`,
  `PopStateEvent` and `HashChangeEvent`, with their constructors.

### What the browser fires

- A click fires `mousedown`, `mouseup` and `click`, and the activation
  behaviour (under "Forms") happens only if `click` isn't cancelled,
  with a checkbox's and radio's change undone if it is (the spec's
  legacy-pre-activation and legacy-canceled-activation behaviours).
- Typing fires `keydown`, `beforeinput`, `input` and `keyup`; leaving a
  changed field fires `change`; checkboxes, radios and selects fire
  `input` and `change`.
- Focus fires `blur`, `focusout`, `focus` and `focusin`.
- Moving the mouse (or dragging, with `buttons` 1) makes the element
  under it the hovered one, outside any shadow tree, and fires the
  boundary events if that changed, in Chrome's order, as Pointer
  Events' mouse event order gives it: `mouseout` at the old one, then
  `mouseleave` at it and each ancestor the new one isn't in, innermost
  first; `mouseover` at the new one, then `mouseenter` at each ancestor
  the old one wasn't in, outermost first. `mouseover` and `mouseout`
  bubble and can be cancelled, `mouseenter` and `mouseleave` neither;
  each has the other element as `relatedTarget`. Then `mousemove` at
  the new one. Leaving the window hovers nothing.
- The cursor is the `cursor` of what's under the pointer, the element
  a click there would reach (CSS Basic User Interface 4 section
  5.1.1); `auto` is the I-beam over text or a text control and the
  arrow otherwise; links are `pointer`, from the default style sheet,
  as Chrome's. The window shows macOS's cursor for it, the arrow where
  macOS has none (`help`, `wait`, `progress`, `move`, `cell`, the
  diagonal resizes, `all-scroll` and the zooms); `none` shows nothing.
  `url()` cursors are read past and their keyword used.
- The tooltip is the hovered element's advisory information: the
  `title` of it or its nearest ancestor with one, an empty one meaning
  none (HTML 3.2.6.1), shown by the window's own tooltip when the
  pointer rests.
- `pointer-events: none` (inherited, `auto` or `none`) takes a box, or
  its text, out of hit testing, so clicks and the pointer reach what's
  under it; what's in it with `auto` is still hit.
- Submitting fires `submit` and `formdata`; invalid controls fire
  `invalid`; resetting fires `reset`.
- CSS animations and transitions fire `animationstart` and the rest
  (under "Animations and transitions").
- Loading fires `DOMContentLoaded` and `load`; history fires
  `popstate` and `hashchange`; a script that fails to load fires
  `error` at its element.

### The browser's objects

- `window` and `self`, `document`, `console` (`log`, `info`, `warn`,
  `error`, `debug`, `trace`, `dir` and `assert`, written to the
  terminal as Chrome's console shows them), `setTimeout`,
  `setInterval`, `clearTimeout`, `clearInterval`, `queueMicrotask`,
  `requestAnimationFrame`, `alert`, `confirm`, `scrollTo`, `atob` and
  `btoa`, `structuredClone`, `navigator`, and `crypto.randomUUID()`;
  `innerWidth`, `innerHeight` and `scrollY`.
- `location`: its parts as getters, its setters, `assign`, `replace`
  and `reload`, each navigating; changing only the fragment doesn't
  reload.
- `history`: `length`, `state`, `go()`, `back()`, `forward()`,
  `pushState` and `replaceState`, which change the URL and history
  without loading; a URL of another origin throws `SecurityError`.
- `URL` and `URLSearchParams`, on `net/`'s URL parser, as the URL spec
  defines them; `URLSearchParams` takes a string, a record or a
  sequence of pairs, and serialises with the
  `application/x-www-form-urlencoded` serialiser forms use.
- `fetch()`, with `Headers` and `Response` (`ok`, `status`,
  `statusText`, `headers`, `url`, `type`, `redirected`, `text()`,
  `json()`, `blob()` and `clone()`): it takes a URL and an init
  dictionary (`method`, `headers`, `body` as a string,
  `URLSearchParams` or a `Blob`,
  `mode`, `credentials`), and resolves with the response, filtered as
  under "The network".
- `localStorage` and `sessionStorage` (under "Storage").
- `Blob`, `File`, `URL.createObjectURL` and `URL.revokeObjectURL`
  (under "Blobs").
- `IntersectionObserver` (under "IntersectionObserver").

### IntersectionObserver

Intersection Observer, in `bindings/intersection.cpp`, as Blink's
`IntersectionObserver` and `IntersectionGeometry`:

- **The constructor:** a callback and `root` (an element, a document or
  null, the implicit root, the viewport), `rootMargin` and `threshold`.
  `rootMargin` is one to four absolute lengths (floored to whole
  pixels, as Blink does) or percentages, as `margin` takes them, else
  a `SyntaxError` with Blink's messages; `threshold` a number or a
  list, each from 0 to 1 or a `RangeError`, sorted, `[0]` if empty.
  The getters give `root`, `rootMargin` as four values (`"400px 400px
  400px 400px"`) and `thresholds`, the same frozen array each time.
- **`observe`** adds a target with a previous threshold index of -1,
  so its first update always queues an entry; `unobserve`,
  `disconnect` and `takeRecords`. An observer is kept while it has
  targets, as its targets keep it.
- **Each update** (section 3.2.10), after layout in each frame and when
  the window scrolls: for each observer whose root is in the document,
  the root's rectangle: the viewport, or an element root's padding box
  if it clips, else its border box; grown by `rootMargin`, top and
  bottom percentages of its height and left and right of its width, as
  Blink resolves them. For each target, its border box in the viewport,
  clipped by each box on its containing block chain below the root
  that clips (an element root must be on that chain, else it doesn't
  intersect), then by the root's rectangle. Edges touching intersect,
  with no area. The ratio is the intersection's area over the
  target's, or 1 for a target of no area that intersects; the
  threshold index, the first threshold above the ratio, or 0 if it
  doesn't intersect. A change of index or of intersecting queues an
  `IntersectionObserverEntry` (`time`, `rootBounds`,
  `boundingClientRect`, `intersectionRect`, `isIntersecting`,
  `intersectionRatio` and `target`, its rectangles `DOMRectReadOnly`s
  with `toJSON`), and one task calls each observer with entries.
- A target not rendered (no box of its own) doesn't intersect.

Where tinybrowser does less:

- No `scrollMargin`, `delay`, `trackVisibility` or `isVisible`
  (Intersection Observer 2), and no `IntersectionObserverEntry` or
  `DOMRectReadOnly` constructors, `DOMRect` or `getBoundingClientRect`.
- An inline target has no box of its own here, so never intersects;
  sticky positioning and transforms aren't taken into the target's
  rectangle.

### Errors

An uncaught exception, in a script, a listener or a timer, is written
to the terminal as Chrome's console shows it: `Uncaught TypeError: x
is not a function`, then the script's URL and line. The page goes on.

### Where tinybrowser does less

- A request blocks the page while it waits, as `Fetch` is sync; the
  window stays live.
- `requestAnimationFrame` is a 16ms timer, not tied to frames.
- No `document.write`, workers, `element.style`, `getComputedStyle`
  or `MutationObserver`.
- No pointer events (`pointerover`, `pointermove` and the rest),
  `keypress`, `pagehide` or `unload`; `screenX` and `screenY` are the
  same as `clientX` and `clientY`.
- The hovered element changes only when the pointer moves, not when
  the page moves under a still pointer, where Chrome sends itself a
  fake mouse move after layout.

## Storage

`localStorage` and `sessionStorage`, as Web Storage's `Storage`
interface: `length`, `key()`, `getItem()`, `setItem()`,
`removeItem()`, `clear()`, and each item as a property
(`localStorage.token`). Keys are kept in sorted order. An area is a
`storage::Area` (`storage/storage.cpp`).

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

The browser keeps every area, and renderers use them as Chrome's
`StorageArea` interface does:

- A renderer reads an origin's whole area with a sync `StorageGetAll`
  the first time a page uses it, keeps a copy, and sends each change
  without waiting for a reply.
- The quota is checked in both: in the renderer, to answer `setItem`
  at once, and in the browser, which doesn't trust it, as Chrome's
  10 MiB quota is "enforced in renderer processes and the browser
  process".
- An origin not of the renderer's site is a bad message.

### Where tinybrowser does less

- The `storage` event, which fires in other windows of the same
  origin, never fires: there's one window.

## Blobs

`Blob` and `File` (`bindings/blob.cpp`), as the File API defines them:

- **`new Blob(parts, {type, endings})`:** each part is a blob, whose
  bytes are copied, or a string, as UTF-8, with its line endings made
  LF if `endings` is `native`. `type` is lowercased, or empty if it
  has anything but printable ASCII.
- **`size`, `type`, `slice(start, end, type)`:** negative offsets count
  from the end; the slice's type is only the one given.
- **`text()`:** the bytes decoded as UTF-8, a BOM dropped, in a task.
- **`new File(bits, name, {type, lastModified})`:** a blob with `name`
  and `lastModified`, now if not given.

A blob's bytes live in the browser, as Chrome's `BlobRegistry` keeps
them (`browser/blobs.cpp`); the renderer's `Blob` holds only its id, a
random UUID, its size and its type:

- `RegisterBlob` sends its items: bytes, or a range of a blob the
  renderer already holds, so `slice()` and blob parts copy nothing
  across. A range past a blob's end, or of one it doesn't hold, is a
  bad message.
- `ReleaseBlob` when the `Blob` is collected; `ReadBlob` for `text()`.
- A renderer's blobs go when it ends.

`fetch()` takes a blob as its body: the request carries its id, and
its type becomes `Content-Type` if it has one and none was set
(Fetch's "extract a body"). `Response.blob()` makes a blob of the
reply's body, its type the `Content-Type`.

### Blob URLs

`URL.createObjectURL(blob)` makes `blob:` + the document's origin +
`/` + a UUID, and the browser's store maps it to the blob, with the
origin and the renderer that made it. The browser checks that the
URL's origin is the document's; one that isn't is a bad message.

- **`revokeObjectURL(url)`:** removes it, if it's there and was made
  by the same origin; otherwise does nothing, as the File API says.
- **When the document goes,** its URLs go, as the File API's unloading
  cleanup says.
- **Fetching it** is under "The network". The URL is looked up
  without its fragment.

### Where tinybrowser does less

- No `arrayBuffer()`, `bytes()` or `stream()`, nor `ArrayBuffer`
  parts.
- A blob URL is resolved when it's fetched, where the spec captures
  its entry when the URL is parsed, so one revoked in between fails.
- `Response.blob()`'s type is the header as it is, not parsed as a MIME
  type.
- All of a blob's bytes are kept in memory, where Chrome moves big ones
  to disk.

## The URL box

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

## Stages

tinybrowser was built in these stages, each tried by hand and
committed; `TODO.md` has each one's tasks.

| Stage | What it added |
|---|---|
| 1 | URLs, the HTTP client, decoding, the HTML tokeniser |
| 2 | The DOM, tree construction, block and inline layout, the window, scrolling and links |
| 3 | CSS: parsing, selectors, the cascade, the box model, flexbox |
| 4 | CSS grid |
| 5 | Tables |
| 6 | Forms: the controls, focus, typing, validation, submitting |
| 7 | JavaScript: the engine, the DOM bindings, the event loop, the browser's objects |
| 8 | Origins: main fetch, CORS with preflights, `localStorage` and `sessionStorage` |
| 9 | Bytecode, as V8's Ignition, in place of a tree-walking interpreter |
| 10 | Browser and renderer processes, sites, IPC, the sandbox |
| 11 | The URL box |
| 12 | `Blob`, `File` and blob URLs; images, lazy loading, `aspect-ratio` and `object-fit` |
| 13 | Incremental style and layout: invalidation sets, the kept box tree and the layout cache |
| 14 | Positioning, `z-index` and Appendix E's painting order; `calc()`, `min()`, `max()` and `clamp()` |
| 15 | `<dialog>`, the top layer, `::backdrop`, inertness and Escape; the intrinsic size keywords |
| 16 | Web fonts: `@font-face`, font matching, loading and `font-display` |
| 17 | `@media` with widths and `prefers-reduced-motion`; `:has()` |
| 18 | The pointer: boundary events, `:hover` and `:active`, `cursor`, `pointer-events` and tooltips |
| 19 | Generated content and counters; shadows, gradients, transforms and `clip-path`; letter spacing, underline offset and numeric variants; `accent-color` and `appearance` |
| 20 | SVG: `<svg>` as a replaced element with `viewBox`, `<rect>`, `<line>`, fill and stroke, `<title>` tooltips |
| 21 | File inputs and their picker; drag and drop with macOS's drag session; files dropped from Finder |
| 22 | CSS animations and transitions, animated GIFs, `IntersectionObserver`, and `Intl.DateTimeFormat` with `toLocaleString` |
