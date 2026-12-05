# tinybrowser

A web browser in C++, built for learning how real browsers such as Chrome work, as tinyproxy is for nginx. It follows the web's specs, cut down to a subset; where a spec leaves a choice to the browser, it does what Chromium does. It borrows ideas from Chromium and V8, never their code.

How it works in detail is in [DESIGN.md](DESIGN.md); the work list is in [TODO.md](TODO.md).

## Running it

It's C++20 plus macOS's own drawing APIs, so it runs only on macOS.

```
make -C tinybrowser
tinybrowser/tinybrowser http://localhost:8080/
```

- Opens a window on the page, with a URL box above it.
- Only `http://` URLs load: there's no TLS, as across tinyAmazon.
- `--print-bytecode` prints each JavaScript function's bytecode, in V8's format.

## The two halves

| Half | Does | Like |
|---|---|---|
| The engine (`js/`) | Parses and runs JavaScript; knows nothing of pages, the DOM or the network | V8 |
| The browser (everything else) | Fetching, HTML and CSS, layout, drawing, and the objects scripts get (`document`, `fetch`, `localStorage`) | Blink and the rest of Chrome |

## Showing a page

Each step's output is the next step's input, as in Chromium:

```
URL ─► fetch ─► tokenise ─► build the tree ─► style ─► layout ─► paint ─► draw
```

- **Fetch:** its own HTTP/1.1 client, on sockets.
- **Tokenise, build the tree:** the HTML spec's two parsing stages, giving the DOM.
- **Style:** each element's computed style, from the cascade.
- **Layout:** each box's size and position, written onto the box tree itself (Chromium keeps a separate fragment tree).
- **Paint:** a list of drawing commands (the display list), drawn into the window.

Scripts run on the HTML spec's event loop: a task, then every microtask (promise callbacks), then style, layout and paint again when a new frame is due.

## Processes

Split as Chrome is:

- **Browser process:** the window, input, history, network, storage and clipboard.
- **Renderer process:** parsing, style, layout, paint and the engine; locked to one site, in a sandbox with no network, files or window.

They talk through typed messages declared in `ipc/page.mojom`, as Chrome's Mojo does.

## End to end

A navigation starts in the browser process. It comes from the URL box, Back or Reload, or from the renderer, which sends a `Navigate` message when the page follows a link. The browser's network thread looks the host up with `getaddrinfo`, opens a socket, sends a `GET`, and reads the reply, following any redirects. This happens off the main thread, so the window stays responsive while it waits. With the reply in, the browser chooses a renderer process for the page's site and adds the history entry. It sends the renderer `CommitNavigation`, with the whole body, over the IPC channel.

In the renderer, the bytes are decoded into text. The tokeniser turns the text into tokens, and tree construction builds the DOM from them. A `<script>` pauses the parser while the engine compiles it to bytecode and runs it. A script, a style sheet or a `fetch()` call that needs the network goes back to the browser as a `Fetch` message. The browser checks CORS before the reply comes back.

Once the DOM is built, style works out each element's computed style from the cascade. Layout builds the box tree and gives each box its size and position. Paint walks the laid-out boxes to make the display list of drawing commands. The renderer sends the display list to the browser in a `Frame` message, and the window draws it with CoreGraphics and CoreText.

Input goes the other way. A click or key press is sent to the renderer as a message, where it becomes a task on the event loop. The task runs, then every microtask. If anything changed, style, layout and paint run again, and a new `Frame` goes to the window.

## What's in it

| Stage | Adds |
|---|---|
| 1 | URLs, the HTTP client, decoding, the HTML tokeniser |
| 2 | The DOM, block and inline layout, the window, links |
| 3 | CSS: selectors, the cascade, the box model, flexbox |
| 4 | CSS grid |
| 5 | Tables |
| 6 | Forms: inputs, focus, typing, submitting |
| 7 | JavaScript: the engine, DOM bindings, the event loop |
| 8 | Origins: CORS with preflights, `localStorage` |
| 9 | Bytecode, as V8's Ignition |
| 10 | Browser and renderer processes |
| 11 | The URL box |
| 12 | Blobs, images |

## Code layout

| Folder | Holds |
|---|---|
| `browser/` | The browser process: navigation, history, renderers, network thread |
| `renderer/` | The renderer process and its sandbox profile |
| `ipc/` | Messages between them, and their generator |
| `platform/` | Window, input and drawing on Cocoa, CoreGraphics and CoreText (the only Objective-C++) |
| `net/` | URLs and the HTTP client |
| `html/` | Decoding, the tokeniser, tree construction |
| `dom/` | The document's nodes |
| `css/` | Parsing, selectors, the cascade |
| `layout/` | The box tree, and laying it out |
| `paint/` | The display list |
| `images/` | The `img` element and its request |
| `forms/`, `editing/` | Form controls; typing in text fields |
| `js/` | The engine |
| `bindings/` | The DOM's objects for scripts, and the event loop |
| `storage/` | `localStorage` and `sessionStorage` |
| `util/` | UTF-8 |
