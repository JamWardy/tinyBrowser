CXX ?= c++
# compile_flags.txt repeats these, for clangd, with -xobjective-c++ so it
# reads .h and .mm files right.
CXXFLAGS = -std=c++20 -Wall -Wextra -Wpedantic -g -I.
# platform/ is Objective-C++, with ARC managing its Cocoa objects.
OBJCXXFLAGS = $(CXXFLAGS) -fobjc-arc
LDLIBS = -framework Cocoa -framework CoreText

SRCS = main.cpp \
       util/utf8.cpp \
       net/url.cpp net/http.cpp \
       html/input.cpp html/tokeniser.cpp html/tree_builder.cpp \
       dom/node.cpp \
       layout/box_tree.cpp layout/layout.cpp \
       paint/paint.cpp
MMSRCS = platform/text.mm platform/window.mm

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

clean:
	rm -rf build tinybrowser

.PHONY: all clean

-include $(DEPS)
