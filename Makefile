CXX ?= c++
# compile_flags.txt repeats these, for clangd, with -xobjective-c++ so it
# reads .h and .mm files right.
# build/ holds generated sources too, such as css/html_css.inc.
CXXFLAGS = -std=c++20 -Wall -Wextra -Wpedantic -g -I. -Ibuild
# platform/ is Objective-C++, with ARC managing its Cocoa objects.
OBJCXXFLAGS = $(CXXFLAGS) -fobjc-arc
LDLIBS = -framework Cocoa -framework CoreText -framework ImageIO -framework UniformTypeIdentifiers

SRCS = main.cpp \
       browser/browser.cpp browser/network.cpp browser/site.cpp browser/blobs.cpp \
       renderer/renderer.cpp renderer/focus.cpp renderer/select_popup.cpp renderer/validation_bubble.cpp \
       ipc/channel.cpp build/ipc/page.cpp \
       util/utf8.cpp util/uuid.cpp \
       net/url.cpp net/http.cpp net/fetch.cpp \
       html/input.cpp html/tokeniser.cpp html/tree_builder.cpp \
       dom/node.cpp \
       forms/elements.cpp forms/validation.cpp forms/submit.cpp \
       images/image_element.cpp \
       editing/editor.cpp \
       storage/storage.cpp \
       js/lexer.cpp js/parser.cpp js/value.cpp js/object.cpp js/runtime.cpp \
       js/bytecode.cpp js/scopes.cpp js/compiler.cpp js/interpreter.cpp js/modules.cpp js/regexp.cpp \
       js/builtins/core.cpp js/builtins/number.cpp js/builtins/string.cpp js/builtins/array.cpp \
       js/builtins/collections.cpp js/builtins/promise.cpp js/builtins/json.cpp js/builtins/date.cpp js/builtins/intl.cpp \
       js/builtins/regexp.cpp \
       bindings/support.cpp bindings/script_host.cpp bindings/events.cpp bindings/dom_impl.cpp bindings/html_impl.cpp \
       bindings/window.cpp bindings/blob.cpp bindings/images.cpp bindings/dialogs.cpp bindings/drag.cpp bindings/intersection.cpp build/bindings/generated.cpp \
       css/tokeniser.cpp css/parser.cpp css/selectors.cpp css/properties.cpp \
       css/cascade.cpp css/media.cpp css/style_engine.cpp css/hints.cpp css/grid_values.cpp css/interpolation.cpp css/animations.cpp \
       fonts/font_faces.cpp layout/box_tree.cpp layout/layout.cpp layout/flex.cpp layout/grid.cpp layout/table.cpp layout/replaced.cpp layout/hit_test.cpp layout/positioned.cpp layout/stacking.cpp layout/svg.cpp \
       paint/paint.cpp
MMSRCS = platform/text.mm platform/draw.mm platform/window.mm platform/image.mm platform/datetime.mm

# Objects and .d files go in build/, in the same folders as their sources.
OBJS = $(SRCS:%.cpp=build/%.o) $(MMSRCS:%.mm=build/%.o)
DEPS = $(OBJS:.o=.d)

all: tinybrowser

tinybrowser: $(OBJS)
	$(CXX) $(OBJS) $(LDLIBS) -o $@

# -MMD -MP write a .d file per object listing the headers it includes,
# so editing a header rebuilds every file that uses it.
build/%.o: %.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -MMD -MP -c $< -o $@

build/%.o: %.mm
	@mkdir -p $(dir $@)
	$(CXX) $(OBJCXXFLAGS) -MMD -MP -c $< -o $@

# The default style sheet, built into the binary as a string literal.
build/css/html_css.inc: css/html.css
	@mkdir -p $(dir $@)
	{ printf 'UR"css('; cat $<; printf ')css"\n'; } > $@

build/css/cascade.o: build/css/html_css.inc

# The renderer's sandbox profile, built in the same way.
build/renderer/renderer_sb.inc: renderer/renderer.sb
	@mkdir -p $(dir $@)
	{ printf 'R"sb('; cat $<; printf ')sb"\n'; } > $@

build/renderer/renderer.o: build/renderer/renderer_sb.inc

# The messages between the processes, written from ipc/page.mojom.
build/ipc/page.h build/ipc/page.cpp: ipc/page.mojom ipc/generate.py
	python3 ipc/generate.py ipc/page.mojom
	@touch build/ipc/page.h build/ipc/page.cpp

$(filter build/browser/%.o build/renderer/%.o build/build/ipc/%.o,$(OBJS)): build/ipc/page.h

# The DOM's bindings, written from the IDL; generate.py leaves the files
# alone when they come out the same, so nothing rebuilds needlessly.
IDL = $(wildcard bindings/*.idl)
build/bindings/impl.h build/bindings/generated.cpp: $(IDL) bindings/generate.py
	python3 bindings/generate.py $(IDL)
	@touch build/bindings/impl.h build/bindings/generated.cpp

$(filter build/bindings/%.o build/build/%.o build/renderer/%.o,$(OBJS)): build/bindings/impl.h

clean:
	rm -rf build tinybrowser

.PHONY: all clean

-include $(DEPS)
