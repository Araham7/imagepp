#!/bin/sh
# Downloads the AI models (Stage 10d) into a folder and checks their SHA-256.
#
#   tools/fetch-models.sh            -> ./models
#   tools/fetch-models.sh /opt/imagepp/models
#
# Then set AI_MODELS_DIR to that folder (the Docker image has them in /opt/imagepp/models).
# About 43 MB in all. Licences: THIRD-PARTY-NOTICES.md.
set -eu
DIR=${1:-./models}
mkdir -p "$DIR"

fetch() {  # name url sha256
  if [ -f "$DIR/$1" ] && echo "$3  $DIR/$1" | sha256sum -c - >/dev/null 2>&1; then
    echo "ok       $1"
    return
  fi
  echo "fetching $1"
  curl -fsSL --retry 3 -o "$DIR/$1.part" "$2"
  if ! echo "$3  $DIR/$1.part" | sha256sum -c - >/dev/null 2>&1; then
    echo "$1: SHA-256 does not match (got $(sha256sum "$DIR/$1.part" | cut -d' ' -f1))" >&2
    rm -f "$DIR/$1.part"
    exit 1
  fi
  mv "$DIR/$1.part" "$DIR/$1"
}

# tagging: MobileNetV2 trained on ImageNet (ONNX model zoo, Apache-2.0)
fetch mobilenetv2-7.onnx \
  https://media.githubusercontent.com/media/onnx/models/main/validated/vision/classification/mobilenet/model/mobilenetv2-7.onnx \
  c1c513582d56afceff8516c73804e484c81c6a830712ab6d682253f4a3cd042f
# background removal: U^2-Net-p (Apache-2.0), the ONNX export published by rembg (MIT)
fetch u2netp.onnx \
  https://github.com/danielgatis/rembg/releases/download/v0.0.0/u2netp.onnx \
  309c8469258dda742793dce0ebea8e6dd393174f89934733ecc8b14c76f4ddd8
# moderation: Yahoo open_nsfw (BSD-2-Clause)
fetch open_nsfw.prototxt \
  https://raw.githubusercontent.com/yahoo/open_nsfw/master/nsfw_model/deploy.prototxt \
  a359e2d7b23abca938bb52580acf578c1b78870263fea814afa294fb4f315a4b
fetch open_nsfw.caffemodel \
  https://raw.githubusercontent.com/yahoo/open_nsfw/master/nsfw_model/resnet_50_1by2_nsfw.caffemodel \
  74b7c0374425c2b324f73b134f8a7254eab9bbddc9e452a22d934b8c17015ad2

echo "models in $DIR (set AI_MODELS_DIR=$DIR)"
