#!/bin/sh
# 在独立 Playfast-Alpine WSL2 实例内构建并冒烟验证 linux-x86_64 与 linux-aarch64 静态 musl 服务器二进制。
# 调用方式：/bin/sh build_linux_wsl.sh <repo_wsl_path> <out_wsl_path> <version>

set -eu

REPO_DIR="$1"
OUT_DIR="$2"
VERSION="$3"

if [ -z "$REPO_DIR" ] || [ -z "$OUT_DIR" ] || [ -z "$VERSION" ]; then
    echo "usage: build_linux_wsl.sh <repo_wsl_path> <out_wsl_path> <version>" >&2
    exit 2
fi

# 0) 自动检查并按需补齐 Alpine 静态 musl 构建工具链（x86_64 原生 + aarch64 交叉 sysroot + QEMU）
if [ ! -f /usr/lib/libssl.a ] || [ ! -f /opt/sysroot-aarch64/usr/lib/libssl.a ] || ! command -v clang++ >/dev/null 2>&1 || ! command -v llvm-strip >/dev/null 2>&1; then
    echo "==> [WSL] Installing Alpine static musl x86_64 & aarch64 toolchains ..."
    cat > /etc/apk/repositories <<'EOF'
https://mirrors.ustc.edu.cn/alpine/v3.21/main
https://mirrors.ustc.edu.cn/alpine/v3.21/community
https://dl-cdn.alpinelinux.org/alpine/v3.21/main
https://dl-cdn.alpinelinux.org/alpine/v3.21/community
EOF
    apk update
    apk add --no-cache \
        alpine-keys build-base cmake samurai clang lld llvm19 \
        linux-headers openssl-dev openssl-libs-static zlib-static \
        file tar gzip curl ca-certificates qemu-aarch64
    mkdir -p /opt/sysroot-aarch64/etc/apk
    cp /etc/apk/repositories /opt/sysroot-aarch64/etc/apk/repositories
    apk --root /opt/sysroot-aarch64 --keys-dir /usr/share/apk/keys/aarch64 --arch aarch64 --initdb --no-cache --no-scripts add \
        musl-dev g++ linux-headers openssl-dev openssl-libs-static zlib-static
fi

WORK_ROOT="/tmp/playfast-server-wsl-build"
SRC_STAGE="${WORK_ROOT}/src"
rm -rf "${WORK_ROOT}"
mkdir -p "${SRC_STAGE}" "${OUT_DIR}"

echo "==> [WSL] Staging server sources into ext4 (${SRC_STAGE}) ..."
cp "${REPO_DIR}/CMakeLists.txt" "${SRC_STAGE}/"
cp -R "${REPO_DIR}/cmake" "${SRC_STAGE}/cmake"
cp -R "${REPO_DIR}/core" "${SRC_STAGE}/core"
cp -R "${REPO_DIR}/server" "${SRC_STAGE}/server"

# 确保版本号与发布参数一致
sed -i "s/project(playfast VERSION [^ )]* LANGUAGES C CXX)/project(playfast VERSION ${VERSION} LANGUAGES C CXX)/" "${SRC_STAGE}/CMakeLists.txt"

STRIP_BIN="strip"
if command -v llvm-strip >/dev/null 2>&1; then
    STRIP_BIN="llvm-strip"
fi

# ---------------------------------------------------------------------------
# 1) 构建与冒烟测试 linux-x86_64 (static musl)
# ---------------------------------------------------------------------------
echo "==> [WSL 1/2] Building static musl playfast-server (linux-x86_64) ..."
BUILD_X64="${WORK_ROOT}/build-x86_64"
cmake -G Ninja -S "${SRC_STAGE}" -B "${BUILD_X64}" \
    -DCMAKE_BUILD_TYPE=Release \
    -DPLAYFAST_SERVER_ONLY=ON \
    -DPLAYFAST_SERVER_STATIC=ON
cmake --build "${BUILD_X64}" --target playfast-server --parallel

BIN_X64="${BUILD_X64}/bin/playfast-server"
"${STRIP_BIN}" --strip-unneeded "${BIN_X64}"

FILE_X64="$(file "${BIN_X64}")"
echo "    [file] ${FILE_X64}"
case "${FILE_X64}" in
    *"x86-64"*"statically linked"*) ;;
    *) echo "[ERROR] linux-x86_64 binary is not a statically linked x86-64 ELF!" >&2; exit 1 ;;
esac

echo "==> [WSL 1/2] Running linux-x86_64 startup & HTTP/auth bootstrap smoke test ..."
SMOKE_X64="${WORK_ROOT}/smoke-x64"
mkdir -p "${SMOKE_X64}"
"${BIN_X64}" --help >/dev/null
"${BIN_X64}" --port 46881 --http-bind 127.0.0.1 --http-port 46882 --data-dir "${SMOKE_X64}" --light --duration 1
if [ ! -s "${SMOKE_X64}/auth_store.json" ]; then
    echo "[ERROR] linux-x86_64 smoke test failed to create auth_store.json!" >&2
    exit 1
fi

# ---------------------------------------------------------------------------
# 2) 交叉构建与 QEMU 冒烟测试 linux-aarch64 (static musl)
# ---------------------------------------------------------------------------
echo "==> [WSL 2/2] Building static musl playfast-server (linux-aarch64) ..."
SYSROOT_ARM64="/opt/sysroot-aarch64"
if [ ! -f "${SYSROOT_ARM64}/usr/lib/libssl.a" ]; then
    echo "[ERROR] Missing aarch64 static OpenSSL sysroot at ${SYSROOT_ARM64}!" >&2
    exit 1
fi

TC_ARM64="${WORK_ROOT}/toolchain-aarch64.cmake"
cat > "${TC_ARM64}" <<EOF
set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR aarch64)
set(CMAKE_SYSROOT "${SYSROOT_ARM64}")
set(CMAKE_C_COMPILER clang)
set(CMAKE_CXX_COMPILER clang++)
set(CMAKE_C_COMPILER_TARGET aarch64-alpine-linux-musl)
set(CMAKE_CXX_COMPILER_TARGET aarch64-alpine-linux-musl)
set(CMAKE_C_FLAGS_INIT "--gcc-toolchain=${SYSROOT_ARM64}/usr")
set(CMAKE_CXX_FLAGS_INIT "--gcc-toolchain=${SYSROOT_ARM64}/usr")
set(CMAKE_EXE_LINKER_FLAGS_INIT "--gcc-toolchain=${SYSROOT_ARM64}/usr -fuse-ld=lld -static")
set(OPENSSL_ROOT_DIR "${SYSROOT_ARM64}/usr")
set(OPENSSL_USE_STATIC_LIBS TRUE)
set(CMAKE_FIND_ROOT_PATH "${SYSROOT_ARM64}" "${SYSROOT_ARM64}/usr")
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)
EOF

BUILD_ARM64="${WORK_ROOT}/build-aarch64"
cmake -G Ninja -S "${SRC_STAGE}" -B "${BUILD_ARM64}" \
    -DCMAKE_TOOLCHAIN_FILE="${TC_ARM64}" \
    -DCMAKE_BUILD_TYPE=Release \
    -DPLAYFAST_SERVER_ONLY=ON \
    -DPLAYFAST_SERVER_STATIC=ON
cmake --build "${BUILD_ARM64}" --target playfast-server --parallel

BIN_ARM64="${BUILD_ARM64}/bin/playfast-server"
llvm-strip --strip-unneeded "${BIN_ARM64}"

FILE_ARM64="$(file "${BIN_ARM64}")"
echo "    [file] ${FILE_ARM64}"
case "${FILE_ARM64}" in
    *"ARM aarch64"*"statically linked"*) ;;
    *) echo "[ERROR] linux-aarch64 binary is not a statically linked ARM aarch64 ELF!" >&2; exit 1 ;;
esac

echo "==> [WSL 2/2] Running linux-aarch64 QEMU user-mode smoke test ..."
qemu-aarch64 "${BIN_ARM64}" --help >/dev/null
SMOKE_ARM64="${WORK_ROOT}/smoke-arm64"
mkdir -p "${SMOKE_ARM64}"
qemu-aarch64 "${BIN_ARM64}" --port 46883 --http-bind 127.0.0.1 --http-port 46884 --data-dir "${SMOKE_ARM64}" --light --duration 1
if [ ! -s "${SMOKE_ARM64}/auth_store.json" ]; then
    echo "[ERROR] linux-aarch64 QEMU smoke test failed to create auth_store.json!" >&2
    exit 1
fi

# ---------------------------------------------------------------------------
# 3) 归档打包与 LF 规范化输出
# ---------------------------------------------------------------------------
echo "==> [WSL] Packaging release tarballs and deployment assets ..."
NORM_ASSETS="${WORK_ROOT}/assets"
mkdir -p "${NORM_ASSETS}"
tr -d '\r' < "${REPO_DIR}/scripts/packaging/server/install-server.sh" > "${NORM_ASSETS}/install-server.sh"
tr -d '\r' < "${REPO_DIR}/scripts/packaging/server/Dockerfile" > "${NORM_ASSETS}/Dockerfile"
tr -d '\r' < "${REPO_DIR}/scripts/packaging/server/docker-compose.yml" > "${NORM_ASSETS}/docker-compose.yml"
chmod 0755 "${NORM_ASSETS}/install-server.sh"
chmod 0644 "${NORM_ASSETS}/Dockerfile" "${NORM_ASSETS}/docker-compose.yml"

pack_arch() {
    arch_name="$1"
    bin_src="$2"
    pkg_dir="${WORK_ROOT}/pkg-${arch_name}/playfast-server-${VERSION}-linux-${arch_name}"
    mkdir -p "${pkg_dir}"
    install -m 0755 "${bin_src}" "${pkg_dir}/playfast-server"
    install -m 0755 "${NORM_ASSETS}/install-server.sh" "${pkg_dir}/install-server.sh"
    install -m 0644 "${NORM_ASSETS}/Dockerfile" "${pkg_dir}/Dockerfile"
    install -m 0644 "${NORM_ASSETS}/docker-compose.yml" "${pkg_dir}/docker-compose.yml"

    tar_out="${OUT_DIR}/playfast-server-${VERSION}-linux-${arch_name}.tar.gz"
    tar -C "${WORK_ROOT}/pkg-${arch_name}" -czf "${tar_out}" "playfast-server-${VERSION}-linux-${arch_name}"
    ls -lh "${tar_out}"
}

pack_arch "x86_64" "${BIN_X64}"
pack_arch "aarch64" "${BIN_ARM64}"

cp "${NORM_ASSETS}/install-server.sh" "${OUT_DIR}/install-server.sh"
cp "${NORM_ASSETS}/Dockerfile" "${OUT_DIR}/Dockerfile"
cp "${NORM_ASSETS}/docker-compose.yml" "${OUT_DIR}/docker-compose.yml"

rm -rf "${WORK_ROOT}"
echo "==> [WSL] Linux multi-arch static server packaging SUCCEEDED!"
