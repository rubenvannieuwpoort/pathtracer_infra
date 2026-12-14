# Path tracer build.
#
#   make deps     fetch Slang, Dear ImGui and Emscripten into third_party/ (system libs: see README)
#   make          build the native (Vulkan + GLFW + ImGui) backend
#   make run      build and run the native backend
#   make web      build the WebGPU backend into build/web (core -> WebAssembly, shaders -> WGSL)
#   make serve    build and serve the WebGPU backend on http://localhost:8000
#   make clean    remove build/ (distclean also removes third_party/)

SLANG_VERSION := 2026.24
IMGUI_VERSION := v1.93.1
EMSDK_VERSION := 7.0.5

BUILD_DIR  := build
NATIVE_OUT := $(BUILD_DIR)/native
WEB_OUT    := $(BUILD_DIR)/web
TP         := third_party

UNAME_S := $(shell uname -s)
UNAME_M := $(shell uname -m)

ifeq ($(UNAME_S),Darwin)
  SLANG_OS := macos
else
  SLANG_OS := linux
endif
ifeq ($(UNAME_M),arm64)
  SLANG_ARCH := aarch64
else
  SLANG_ARCH := $(UNAME_M)
endif

SLANG_DIR := $(TP)/slang
SLANGC    := $(SLANG_DIR)/bin/slangc
IMGUI_DIR := $(TP)/imgui
EMSDK_DIR := $(TP)/emsdk
EMXX      := $(EMSDK_DIR)/upstream/emscripten/em++

# ---------------------------------------------------------------------------
# Core: platform-independent C++ (scene description, GPU data layout) shared by both backends.
# Linked into the native app; compiled to WebAssembly for the web.

CORE_SRCS := $(wildcard core/*.cpp)
CORE_HDRS := $(wildcard core/*.hpp)
STD       := -std=c++23
WARN      := -Wall -Wextra -Wpedantic -Wshadow

# ---------------------------------------------------------------------------
# Shaders: written once in Slang (shaders/), compiled to SPIR-V for native and WGSL for web.
# Every output depends on all sources, since they share modules via `import`.

SLANG_SRCS  := $(wildcard shaders/*.slang)
SLANG_FLAGS := -matrix-layout-column-major -O2

# ---------------------------------------------------------------------------
# Native backend

CXX      ?= clang++
CXXFLAGS ?= -O2 -g
CXXFLAGS += $(STD) -MMD -MP
INCLUDES := -Icore -I$(IMGUI_DIR) -I$(IMGUI_DIR)/backends
PKGS     := glfw3 vulkan
CPPFLAGS += $(INCLUDES) $(shell pkg-config --cflags $(PKGS))
LDLIBS   += $(shell pkg-config --libs $(PKGS))

ifeq ($(UNAME_S),Darwin)
  # Let the binary find libvulkan from Homebrew without DYLD_LIBRARY_PATH.
  LDFLAGS += -Wl,-rpath,$(shell pkg-config --variable=libdir vulkan)
endif

APP_SRCS   := $(wildcard native/src/*.cpp)
IMGUI_SRCS := $(addprefix $(IMGUI_DIR)/,imgui.cpp imgui_draw.cpp imgui_tables.cpp imgui_widgets.cpp \
                backends/imgui_impl_glfw.cpp backends/imgui_impl_vulkan.cpp)

APP_OBJS   := $(APP_SRCS:native/src/%.cpp=$(NATIVE_OUT)/obj/%.o) $(CORE_SRCS:%.cpp=$(NATIVE_OUT)/obj/%.o)
IMGUI_OBJS := $(IMGUI_SRCS:$(TP)/%.cpp=$(NATIVE_OUT)/obj/%.o)

# Each SPIR-V file is one entry point: <file>.<entry>.spv
SPIRV := $(NATIVE_OUT)/shaders/trace.main.spv \
         $(NATIVE_OUT)/shaders/present.vsMain.spv \
         $(NATIVE_OUT)/shaders/present.fsMain.spv

APP := $(NATIVE_OUT)/pathtracer

.PHONY: all native run web serve deps clean distclean
all: native

native: $(APP) $(SPIRV)

# Homebrew's validation layer manifest names its dylib without a path, so let dlopen find it.
ifeq ($(UNAME_S),Darwin)
  RUN_ENV := DYLD_FALLBACK_LIBRARY_PATH=$(shell brew --prefix 2>/dev/null || echo /opt/homebrew)/lib
endif

run: native
	$(RUN_ENV) ./$(APP)

$(APP): $(APP_OBJS) $(IMGUI_OBJS)
	$(CXX) $(LDFLAGS) $^ $(LDLIBS) -o $@

$(NATIVE_OUT)/obj/%.o: native/src/%.cpp | $(IMGUI_DIR)
	@mkdir -p $(@D)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $(WARN) -c $< -o $@

$(NATIVE_OUT)/obj/core/%.o: core/%.cpp
	@mkdir -p $(@D)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $(WARN) -c $< -o $@

# Third-party code: no extra warnings.
$(NATIVE_OUT)/obj/%.o: $(TP)/%.cpp | $(IMGUI_DIR)
	@mkdir -p $(@D)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -c $< -o $@

$(IMGUI_SRCS): | $(IMGUI_DIR)

# Slang names SPIR-V entry points after the source function (-fvk-use-entrypoint-name).
$(NATIVE_OUT)/shaders/%.spv: $(SLANG_SRCS) | $(SLANGC)
	@mkdir -p $(@D)
	$(SLANGC) shaders/$(word 1,$(subst ., ,$*)).slang -entry $(word 2,$(subst ., ,$*)) \
	  -target spirv -profile spirv_1_6 -fvk-use-entrypoint-name $(SLANG_FLAGS) -o $@

-include $(APP_OBJS:.o=.d) $(IMGUI_OBJS:.o=.d)

# ---------------------------------------------------------------------------
# Web backend. JS/HTML are copied as-is, so the dev server only exposes the web app.
# web/wasm/ holds the C++ bindings that expose core to JavaScript.

WEB_SRCS := $(shell find web -type f -not -path 'web/wasm/*')
WEB_DSTS := $(WEB_SRCS:web/%=$(WEB_OUT)/%)
# One WGSL module per Slang file, containing all of its entry points.
WGSL     := $(WEB_OUT)/shaders/trace.wgsl $(WEB_OUT)/shaders/present.wgsl
# core.js is an ES module that loads core.wasm and exports `createCore()`.
WASM_JS  := $(WEB_OUT)/core.js
WASM_SRCS := $(CORE_SRCS) $(wildcard web/wasm/*.cpp)
EMFLAGS  := -O2 -sMODULARIZE -sEXPORT_ES6 -sEXPORT_NAME=createCore -sENVIRONMENT=web \
            -sALLOW_MEMORY_GROWTH -sFILESYSTEM=0 -sEXPORTED_RUNTIME_METHODS=HEAPU8

web: $(WEB_DSTS) $(WGSL) $(WASM_JS)

$(WASM_JS): $(WASM_SRCS) $(CORE_HDRS) | $(EMXX)
	@mkdir -p $(@D)
	$(EMXX) $(STD) $(WARN) -Icore $(EMFLAGS) $(WASM_SRCS) -o $@

$(WEB_OUT)/shaders/%.wgsl: $(SLANG_SRCS) | $(SLANGC)
	@mkdir -p $(@D)
	$(SLANGC) shaders/$*.slang -target wgsl $(SLANG_FLAGS) -o $@

$(WEB_OUT)/%: web/%
	@mkdir -p $(@D)
	cp $< $@

serve: web
	python3 -m http.server 8000 --bind 127.0.0.1 --directory $(WEB_OUT)

# ---------------------------------------------------------------------------
# Dependencies

deps: $(SLANGC) $(IMGUI_DIR) $(EMXX)

$(SLANGC):
	@mkdir -p $(SLANG_DIR)
	curl -fL --retry 3 -o $(TP)/slang.tar.gz \
	  https://github.com/shader-slang/slang/releases/download/v$(SLANG_VERSION)/slang-$(SLANG_VERSION)-$(SLANG_OS)-$(SLANG_ARCH).tar.gz
	tar -xzf $(TP)/slang.tar.gz -C $(SLANG_DIR)
	rm $(TP)/slang.tar.gz
	@touch $@

$(IMGUI_DIR):
	git clone --depth 1 --branch $(IMGUI_VERSION) https://github.com/ocornut/imgui.git $@

$(EMXX):
	git clone --depth 1 --branch $(EMSDK_VERSION) https://github.com/emscripten-core/emsdk.git $(EMSDK_DIR)
	cd $(EMSDK_DIR) && ./emsdk install $(EMSDK_VERSION) && ./emsdk activate $(EMSDK_VERSION)

clean:
	rm -rf $(BUILD_DIR)

distclean: clean
	rm -rf $(TP)
