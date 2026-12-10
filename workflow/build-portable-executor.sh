#!/usr/bin/env bash
set -euo pipefail

mode=${1:?usage: build-portable-executor.sh emscripten|wasi}
repo_root=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
build_root=${BUILD_ROOT:-"$repo_root/build/portable-executor/$mode"}
prefix="$build_root/libxml-install"
source_dir="$build_root/libxml2-2.14.6"
archive="$build_root/libxml2-2.14.6.tar.xz"
iconv_prefix="$build_root/libiconv-install"

mkdir -p "$build_root"
curl -fsSL --retry 3 --retry-connrefused \
  https://download.gnome.org/sources/libxml2/2.14/libxml2-2.14.6.tar.xz -o "$archive"
printf '%s  %s\n' '7ce458a0affeb83f0b55f1f4f9e0e55735dbfc1a9de124ee86fb4a66b597203a' "$archive" | sha256sum --check
tar -xJf "$archive" -C "$build_root"

cross_args=()
if [[ "$mode" == wasi ]]; then
  : "${WASI_SDK_PATH:?WASI_SDK_PATH must point to the pinned wasi-sdk}"
  toolchain="$WASI_SDK_PATH/share/cmake/wasi-sdk-p1.cmake"
  cross_args+=("-DCMAKE_TOOLCHAIN_FILE=$toolchain")
  cpp_flags='-fwasm-exceptions -mllvm -wasm-use-legacy-eh=false'
  exe_flags='-fwasm-exceptions'
  iconv_archive="$build_root/libiconv-1.18.tar.gz"
  iconv_source="$build_root/libiconv-1.18"
  curl -fsSL --retry 3 --retry-connrefused \
    https://ftp.gnu.org/gnu/libiconv/libiconv-1.18.tar.gz -o "$iconv_archive"
  printf '%s  %s\n' '3b08f5f4f9b4eb82f151a7040bfd6fe6c6fb922efe4b1659c66ea933276965e8' "$iconv_archive" | sha256sum --check
  tar -xzf "$iconv_archive" -C "$build_root"
  # libiconv always compiles this gnulib fallback, even when configure's
  # function cache says the host has getdtablesize(). WASI has no getrlimit;
  # the fixed return value is sufficient for this descriptor-limit query.
  cat > "$iconv_source/srclib/getdtablesize.c" <<'EOF'
int getdtablesize(void) { return 256; }
EOF
  # POSIX signal delivery has no WASI implementation. Iconv conversion does
  # not require raising signals; fail explicitly if another path requests it.
  cat > "$iconv_source/srclib/raise.c" <<'EOF'
#include <errno.h>
int raise(int signal_number) {
  (void)signal_number;
  errno = ENOSYS;
  return -1;
}
EOF
  cat > "$iconv_source/srclib/sigprocmask.c" <<'EOF'
#include <errno.h>
int sigprocmask(int how, const void *set, void *old_set) {
  (void)how;
  (void)set;
  (void)old_set;
  errno = ENOSYS;
  return -1;
}
EOF
  (
    cd "$iconv_source"
    CC="$WASI_SDK_PATH/bin/clang" AR="$WASI_SDK_PATH/bin/llvm-ar" \
      RANLIB="$WASI_SDK_PATH/bin/llvm-ranlib" \
      ac_cv_func_getdtablesize=yes ./configure \
      --host=wasm32-wasi --prefix="$iconv_prefix" --enable-static --disable-shared --disable-nls
    make -j2
    make install
    cat > wasi_printf_compat.c <<'EOF'
#include <stdarg.h>
#include <stdio.h>
int rpl_printf(const char *format, ...) {
  va_list args;
  va_start(args, format);
  int result = vprintf(format, args);
  va_end(args);
  return result;
}
int rpl_fprintf(FILE *stream, const char *format, ...) {
  va_list args;
  va_start(args, format);
  int result = vfprintf(stream, format, args);
  va_end(args);
  return result;
}
EOF
    "$WASI_SDK_PATH/bin/clang" -c wasi_printf_compat.c -o wasi_printf_compat.o
    "$WASI_SDK_PATH/bin/llvm-ar" rcs "$iconv_prefix/lib/libiconv.a" wasi_printf_compat.o
  )
elif [[ "$mode" == emscripten ]]; then
  cpp_flags=''
  exe_flags=''
else
  echo "unknown portable executor target: $mode" >&2
  exit 2
fi

iconv_args=()
if [[ "$mode" == wasi ]]; then
  iconv_args+=("-DIconv_INCLUDE_DIR=$iconv_prefix/include"
    "-DIconv_LIBRARY=$iconv_prefix/lib/libiconv.a")
fi
libxml_configure=(cmake -S "$source_dir" -B "$build_root/libxml-build")
if [[ "$mode" == emscripten ]]; then
  libxml_configure=(emcmake cmake -S "$source_dir" -B "$build_root/libxml-build")
fi
"${libxml_configure[@]}" \
  "${cross_args[@]}" "${iconv_args[@]}" \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_INSTALL_PREFIX="$prefix" \
  -DBUILD_SHARED_LIBS=OFF \
  -DLIBXML2_WITH_XPATH=ON \
  -DLIBXML2_WITH_OUTPUT=ON \
  -DLIBXML2_WITH_THREADS=OFF \
  -DLIBXML2_WITH_THREAD_ALLOC=OFF \
  -DLIBXML2_WITH_ICONV=ON \
  -DLIBXML2_WITH_MODULES=OFF \
  -DLIBXML2_WITH_PROGRAMS=OFF \
  -DLIBXML2_WITH_TESTS=OFF \
  -DLIBXML2_WITH_HTML=OFF \
  -DLIBXML2_WITH_CATALOG=OFF \
  -DLIBXML2_WITH_SCHEMAS=OFF \
  -DLIBXML2_WITH_SCHEMATRON=OFF \
  -DLIBXML2_WITH_RELAXNG=OFF \
  -DLIBXML2_WITH_XINCLUDE=OFF \
  -DLIBXML2_WITH_XPTR=OFF \
  -DLIBXML2_WITH_READER=OFF \
  -DLIBXML2_WITH_WRITER=OFF \
  -DLIBXML2_WITH_ZLIB=OFF \
  -DLIBXML2_WITH_ICU=OFF \
  -DLIBXML2_WITH_PYTHON=OFF
cmake --build "$build_root/libxml-build" --parallel --target install
if [[ "$mode" == emscripten ]]; then
  "$EMSDK/upstream/bin/llvm-readobj" --file-headers "$prefix/lib/libxml2.a" \
    > "$build_root/libxml-object-headers.txt"
  grep -q 'Format: WASM' "$build_root/libxml-object-headers.txt"
fi

mkdir -p "$build_root/include"
cp -R /usr/include/nlohmann "$build_root/include/"

project_args=(
  -DWORKFLOW_LOCAL_SQLITE=OFF
  -DWORKFLOW_REPLICATED=OFF
  -DWORKFLOW_XML=ON
  -DWORKFLOW_LIBXML2_ROOT="$prefix"
  -DWORKFLOW_NLOHMANN_INCLUDE_DIR="$build_root/include"
  -DCMAKE_BUILD_TYPE=Release
)
if [[ "$mode" == wasi ]]; then
  project_args+=("-DCMAKE_TOOLCHAIN_FILE=$toolchain"
    -DWORKFLOW_WASI=ON
    "-DWORKFLOW_ICONV_ROOT=$iconv_prefix"
    "-DCMAKE_CXX_FLAGS=$cpp_flags" "-DCMAKE_EXE_LINKER_FLAGS=$exe_flags")
elif [[ "$mode" == emscripten ]]; then
  project_args+=(-DCMAKE_CXX_FLAGS=-fexceptions)
fi

if [[ "$mode" == emscripten ]]; then
  emcmake cmake -S "$repo_root/workflow" -B "$build_root/workflow" \
    "${project_args[@]}"
else
  cmake -S "$repo_root/workflow" -B "$build_root/workflow" "${project_args[@]}"
fi
cmake --build "$build_root/workflow" --parallel --target workflow_bpmn_execution_tests

if [[ "$mode" == emscripten ]]; then
  cp "$repo_root/workflow/browser_executor_smoke.html" "$build_root/workflow/"
fi
