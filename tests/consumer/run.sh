#!/bin/sh
# ライブラリをビルドして install し、別のプロジェクト (このディレクトリ) から find_package(orm) で使う。
# 使い方: sh tests/consumer/run.sh <作業ディレクトリ> [ライブラリに渡す cmake の引数...]
# install 先は移動してから使い、ビルドしたディレクトリを参照していないことも確認する。
set -eu
source_dir=$(cd "$(dirname "$0")/../.." && pwd)
# CMAKE_PREFIX_PATH の相対パスは利用側のソースが基準になるので、絶対パスにする。
mkdir -p "$1"
work=$(cd "$1" && pwd)
shift
rm -rf "$work/lib" "$work/install" "$work/prefix" "$work/app"
cmake -S "$source_dir" -B "$work/lib" -G Ninja -DORM_BUILD_TESTS=OFF "$@"
cmake --build "$work/lib"
cmake --install "$work/lib" --prefix "$work/install"
mv "$work/install" "$work/prefix"
rm -rf "$work/lib"
# コンパイラと依存の場所は、利用側にも同じものを渡す。
cmake -S "$source_dir/tests/consumer" -B "$work/app" -G Ninja -DCMAKE_PREFIX_PATH="$work/prefix" "$@"
cmake --build "$work/app"
"$work/app/consumer"
