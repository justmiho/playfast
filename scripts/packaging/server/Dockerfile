# syntax=docker/dockerfile:1
# Playfast Server 多架构（linux/amd64、linux/arm64）静态 musl 构建与极简运行镜像
#
# 构建示例（仓库根目录下执行）：
#   docker build -f scripts/packaging/server/Dockerfile -t playfast-server:latest .
#   docker buildx build --platform linux/amd64,linux/arm64 -f scripts/packaging/server/Dockerfile -t playfast-server:latest .

FROM alpine:3.21 AS builder

RUN apk add --no-cache \
        build-base \
        cmake \
        samurai \
        linux-headers \
        openssl-dev \
        openssl-libs-static \
        zlib-static

WORKDIR /src
COPY CMakeLists.txt ./
COPY cmake ./cmake
COPY core ./core
COPY server ./server

RUN cmake -G Ninja -S /src -B /build \
        -DCMAKE_BUILD_TYPE=Release \
        -DPLAYFAST_SERVER_ONLY=ON \
        -DPLAYFAST_SERVER_STATIC=ON \
    && cmake --build /build --target playfast-server --parallel \
    && strip --strip-unneeded /build/bin/playfast-server

FROM alpine:3.21

RUN apk add --no-cache ca-certificates tzdata \
    && addgroup -g 10881 -S playfast \
    && adduser -u 10881 -S -D -H -h /var/lib/playfast-server -G playfast playfast \
    && mkdir -p /var/lib/playfast-server \
    && chown -R playfast:playfast /var/lib/playfast-server \
    && chmod 0700 /var/lib/playfast-server

COPY --from=builder /build/bin/playfast-server /usr/local/bin/playfast-server

USER playfast
WORKDIR /var/lib/playfast-server
VOLUME ["/var/lib/playfast-server"]

# UDP 36881（信令 + 4B 零拷贝 UDP 中继） + TCP 36882（纯 HTTP API 与网页门户后端，交由前置 Caddy/Nginx 提供 HTTPS）
EXPOSE 36881/udp 36882/tcp

ENTRYPOINT ["/usr/local/bin/playfast-server", "--http-bind", "0.0.0.0", "--http-port", "36882", "--data-dir", "/var/lib/playfast-server"]
