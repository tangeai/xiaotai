# syntax=docker/dockerfile:1@sha256:572cebbc2b15e6f84c077742952674889cb63cd5e9b80abdffcbe587b6f19183
FROM ubuntu:22.04@sha256:f8094bc50f643efc04935a4bc01e4050c7e117cfaefc6653c8215aa876f7762f
SHELL ["/bin/bash", "-euo", "pipefail", "-c"]
RUN test "$(dpkg --print-architecture)" = amd64 && apt-get update && \
    DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
    build-essential ca-certificates git curl wget zip unzip bzip2 cmake ninja-build \
    python3-pip python-is-python3 python3-jsonschema flex bison gawk file rsync libncurses5 \
    && rm -rf /var/lib/apt/lists/*
RUN python3 -m pip install --no-cache-dir setuptools==69.5.1 pycryptodome==3.21.0 \
    click==8.1.8 future==1.0.0 click-option-group==0.5.7 cryptography==44.0.3 \
    jinja2==3.1.6 PyYAML==6.0.2 cbor2==5.6.5 intelhex==2.3.0

ENV SDK_DIR=/opt/bk_avdk_smp \
    XIAOTAI_TOOLCHAIN_DIR=/opt/gcc-arm-none-eabi-10.3-2021.10/bin
ENV PATH="$XIAOTAI_TOOLCHAIN_DIR:$PATH"
RUN --mount=type=secret,id=gnu_arm,required=true \
    echo '97dbb4f019ad1650b732faffcc881689cedc14e2b7ee863d390e0a41ef16c9a3  /run/secrets/gnu_arm' | sha256sum -c - && \
    tar -xjf /run/secrets/gnu_arm -C /opt && test "$(arm-none-eabi-gcc -dumpfullversion)" = 10.3.1
RUN revision=398cab28b938e69ba2071a597daf00845dd080b6 && \
    git init "$SDK_DIR" && \
    git -C "$SDK_DIR" fetch --depth 1 https://github.com/bekencorp/bk_avdk_smp.git "$revision" && \
    git -C "$SDK_DIR" checkout --detach FETCH_HEAD && \
    test "$(git -C "$SDK_DIR" rev-parse HEAD)" = "$revision"

WORKDIR /opt/inputs
COPY platforms/beken/tools/build.sh ./build.sh
COPY platforms/beken/tools/patches/ ./patches/
COPY tools/firmware/containers/bk7258/apply.sh ./apply.sh
RUN export LC_ALL=C && sha256sum build.sh patches/*.patch > patches.sha256 && \
    echo '33f8f3d9a344922ffb92a3cec09780874da15199a3325d3fcf7b87abbf56bb9c  patches.sha256' | sha256sum -c - && \
    bash apply.sh
COPY tools/tirtc_sources.py tools/
COPY net/rtc/sources.json net/rtc/
COPY platforms/beken/third_party/tirtc/include/ rtc/include/
COPY platforms/beken/third_party/tirtc/manifest/ rtc/manifest/
COPY platforms/beken/third_party/tirtc/README.md rtc/
# The authorized 2.6.3 library is deliberately retained in the private image.
RUN --mount=type=secret,id=bk_tirtc,required=true \
    install -Dm644 /run/secrets/bk_tirtc rtc/lib/libTiRTC.a && \
    python3 tools/tirtc_sources.py verify bk7258-avdk3.1.1.10-mini rtc && \
    install -Dm644 rtc/lib/libTiRTC.a /opt/tirtc/libTiRTC.a && rm rtc/lib/libTiRTC.a
WORKDIR /src
