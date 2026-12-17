# syntax=docker/dockerfile:1.7

FROM maven:3.9.11-eclipse-temurin-21-noble AS build

RUN apt-get update \
    && apt-get install --yes --no-install-recommends \
        clang-19 \
        libstdc++-13-dev \
        ccache \
        cmake \
        libgl-dev \
        libgles-dev \
        libosmesa6-dev \
        make \
    && rm -rf /var/lib/apt/lists/*

WORKDIR /src
COPY cxx.cmake ./cxx.cmake
COPY external/djinni/support-lib ./external/djinni/support-lib
COPY external/earcut/include ./external/earcut/include
COPY external/protozero/include ./external/protozero/include
COPY external/vtzero/include ./external/vtzero/include
COPY maps-core ./maps-core

WORKDIR /src/maps-core/jvm
ARG TARGETARCH
ENV CCACHE_BASEDIR=/src \
    CCACHE_COMPRESS=true \
    CCACHE_DIR=/root/.cache/ccache \
    CCACHE_MAXSIZE=10G \
    CMAKE_CXX_COMPILER_LAUNCHER=ccache
RUN --mount=type=cache,id=map-render-cli-maven,target=/root/.m2,sharing=locked \
    --mount=type=cache,id=map-render-cli-ccache-${TARGETARCH},target=/root/.cache/ccache,sharing=locked \
    --mount=type=cache,id=map-render-cli-target-${TARGETARCH}-relwithdebinfo-clang19-v3,target=/src/maps-core/jvm/target,sharing=locked \
    ccache --zero-stats \
    && mvn --batch-mode --no-transfer-progress -Dopenmobilemaps.cxxCompiler=clang++-19 -DskipTests -Dopenmobilemaps.skipNativeDebugBuild=true package \
    && ccache --show-stats \
    && install -D --mode=0644 target/maps-core-4.0.0-SNAPSHOT-cli.jar /opt/package/target/maps-core-4.0.0-SNAPSHOT-cli.jar

FROM ubuntu:24.04 AS runtime

RUN apt-get update \
    && apt-get install --yes --no-install-recommends \
        ca-certificates \
        libgl1 \
        libgles2 \
        libosmesa6 \
        openjdk-21-jre-headless \
    && rm -rf /var/lib/apt/lists/*

WORKDIR /opt/omm-render
COPY --from=build /src/maps-core/jvm/omm-render ./omm-render
COPY --from=build /opt/package/target/maps-core-4.0.0-SNAPSHOT-cli.jar ./target/maps-core-4.0.0-SNAPSHOT-cli.jar

ENV LIBGL_ALWAYS_SOFTWARE=1
ENTRYPOINT ["/opt/omm-render/omm-render"]
