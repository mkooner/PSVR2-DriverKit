#!/usr/bin/env bash
# Copyright 2026, Mehrab Kooner
# SPDX-License-Identifier: BSL-1.0
#
# Recolor (experimental): colour for the headset's camera picture in mixed reality games. Installs, as you (not root),
# what the driver's recolor helper needs into ~/.local/share/PSVR2-DriverKit/recolor (RECOLOR_DIR overrides it):
#
#   onnxruntime/  Microsoft's ONNX Runtime package for Linux (headers and library; the helper is built against it and
#                 loads it, whatever ONNX Runtime the distribution has)
#   webgpu/       ONNX Runtime's WebGPU plugin: the model runs on the GPU through Vulkan, any GPU with a Vulkan driver
#   model/        the colouring model (DDColor-Tiny, Apache-2.0, converted to ONNX for this project; full precision:
#                 the half-precision one gives wrong colours on WebGPU, correlation 0.32 with the CPU, 2026-12-08)
#
# Every download is a pinned version, checked against its SHA-256. Already there and correct: skipped. DriverKit's
# Install dependencies runs it after install-deps.sh when Compile Camera Recolor is ticked; build-driver.sh --recolor too.
#
#   ./install-recolor.sh [--check]     --check: only report what's missing (exit 1 if anything is)
set -euo pipefail
DIR="${RECOLOR_DIR:-$HOME/.local/share/PSVR2-DriverKit/recolor}"
CHECK=0
[ "${1:-}" = --check ] && CHECK=1

ORT_VERSION=1.32.0
ORT_URL="https://github.com/microsoft/onnxruntime/releases/download/v$ORT_VERSION/onnxruntime-linux-x64-$ORT_VERSION.tgz"
ORT_SHA=bb169b7e374731730d2ae406fb39de7be4b315f413a9132efe896261c31bb503
WEBGPU_VERSION=0.6.0
WEBGPU_URL="https://files.pythonhosted.org/packages/98/57/656e7b4071d754674fc9f749bcd9dc0229efc685b084ca71932a34d7cad4/onnxruntime_ep_webgpu-0.6.0-py3-none-manylinux_2_28_x86_64.whl"
WEBGPU_SHA=791d991f2779ae23cdd273d4689413e798080cfa4b736012ec53da8cd14a7c79
MODEL_FILE=ddcolor-tiny-256-b2.onnx
MODEL_URL="https://github.com/mkooner/PSVR2-DriverKit/releases/download/recolor-model-1/$MODEL_FILE"
MODEL_SHA=e215326ec1c1c48853046fa96038369770ce43852474e455102399f4570eee4b

if [ "$(uname -m)" != x86_64 ]; then
	echo "ERROR: recolor's packages are for x86_64 PCs only"
	exit 1
fi
have_ort() { [ -f "$DIR/onnxruntime/include/onnxruntime_cxx_api.h" ] && [ -f "$DIR/onnxruntime/lib/libonnxruntime.so.$ORT_VERSION" ]; }
have_webgpu() { [ -f "$DIR/webgpu/libonnxruntime_providers_webgpu.so" ] && [ "$(cat "$DIR/webgpu/VERSION" 2>/dev/null)" = "$WEBGPU_VERSION" ]; }
have_model() { [ -f "$DIR/model/$MODEL_FILE" ] && echo "$MODEL_SHA  $DIR/model/$MODEL_FILE" | sha256sum -c --status -; }

missing=()
have_ort || missing+=("ONNX Runtime $ORT_VERSION")
have_webgpu || missing+=("WebGPU plugin $WEBGPU_VERSION")
have_model || missing+=("model")
echo "== Recolor: $DIR"
if [ ${#missing[@]} -eq 0 ]; then
	echo "  everything is installed (ONNX Runtime $ORT_VERSION, WebGPU plugin $WEBGPU_VERSION, model)"
	exit 0
fi
echo "  missing: ${missing[*]}"
[ "$CHECK" = 1 ] && exit 1
for t in curl sha256sum tar python3; do
	command -v "$t" >/dev/null || { echo "ERROR: $t isn't installed: run Install dependencies (or install-deps.sh --recolor) first"; exit 1; }
done

TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT
# fetch <url> <sha256> <file>: download into the temporary folder and check it.
fetch() {
	echo "  downloading $(basename "$3")"
	curl -fL --retry 3 --progress-bar -o "$TMP/$3" "$1"
	echo "$2  $TMP/$3" | sha256sum -c --status - || { echo "ERROR: $3 doesn't match its SHA-256 (download damaged or changed): not installed"; exit 1; }
}
mkdir -p "$DIR"
if ! have_ort; then
	fetch "$ORT_URL" "$ORT_SHA" ort.tgz
	mkdir -p "$TMP/ort"
	tar -xzf "$TMP/ort.tgz" -C "$TMP/ort"
	rm -rf "$DIR/onnxruntime"
	mv "$TMP/ort/onnxruntime-linux-x64-$ORT_VERSION" "$DIR/onnxruntime"
	echo "  ONNX Runtime $ORT_VERSION installed"
fi
if ! have_webgpu; then
	fetch "$WEBGPU_URL" "$WEBGPU_SHA" webgpu.whl
	# A wheel is a zip: only the plugin library is needed (python3's zipfile, no unzip needed).
	python3 -I -c 'import sys, zipfile; z = zipfile.ZipFile(sys.argv[1]); open(sys.argv[2], "wb").write(z.read("onnxruntime_ep_webgpu/libonnxruntime_providers_webgpu.so"))' \
		"$TMP/webgpu.whl" "$TMP/libonnxruntime_providers_webgpu.so"
	mkdir -p "$DIR/webgpu"
	mv "$TMP/libonnxruntime_providers_webgpu.so" "$DIR/webgpu/"
	echo "$WEBGPU_VERSION" >"$DIR/webgpu/VERSION"
	echo "  WebGPU plugin $WEBGPU_VERSION installed"
fi
if ! have_model; then
	fetch "$MODEL_URL" "$MODEL_SHA" "$MODEL_FILE"
	mkdir -p "$DIR/model"
	mv "$TMP/$MODEL_FILE" "$DIR/model/"
	echo "  model installed"
fi
echo "  done: recolor's packages are in $DIR"
