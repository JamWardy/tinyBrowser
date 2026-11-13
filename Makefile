CXX ?= c++
# compile_flags.txt repeats these, for clangd, with -xc++ so it reads .h files as C++.
CXXFLAGS = -std=c++20 -Wall -Wextra -Wpedantic -g -I.

SRCS = main.cpp \
       util/utf8.cpp \
       net/url.cpp net/http.cpp \
       html/input.cpp html/tokeniser.cpp

# Objects and .d files go in build/, in the same folders as their sources.
OBJS = $(SRCS:%.cpp=build/%.o)
DEPS = $(OBJS:.o=.d)

all: tinybrowser

tinybrowser: $(OBJS)
	$(CXX) $(OBJS) -o $@

# -MMD -MP write a .d file per object listing the headers it includes,
# so editing a header rebuilds every .cpp file that uses it.
build/%.o: %.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -MMD -MP -c $< -o $@

clean:
	rm -rf build tinybrowser

.PHONY: all clean

-include $(DEPS)
