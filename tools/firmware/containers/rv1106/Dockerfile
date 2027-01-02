# syntax=docker/dockerfile:1
FROM ubuntu:22.04@sha256:f8094bc50f643efc04935a4bc01e4050c7e117cfaefc6653c8215aa876f7762f AS base
SHELL ["/bin/bash", "-euo", "pipefail", "-c"]
RUN test "$(dpkg --print-architecture)" = amd64 && apt-get update && \
    DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
    ca-certificates git build-essential cmake pkg-config curl wget rsync nasm patchelf \
    file xz-utils unzip zip python-is-python3 python3-jsonschema python3-venv python3-pil \
    && rm -rf /var/lib/apt/lists/*
ENV SDK_ROOT=/opt/luckfox-pico \
    TC=arm-rockchip830-linux-uclibcgnueabihf \
    CONFIG=project/cfg/BoardConfig_IPC/BoardConfig-EMMC-Buildroot-RV1106_Luckfox_Pico_Ultra-IPC.mk \
    BR=sysdrv/source/buildroot/buildroot-2023.02.6/output \
    REV=824b817f889c2cbff1d48fcdb18ab494a68f69d1

FROM base AS sdk
RUN apt-get update && DEBIAN_FRONTEND=noninteractive apt-get install -y gcc-multilib g++-multilib \
    ssh gawk bc bison flex autoconf gperf expect texinfo fakeroot cpio libssl-dev libncurses5-dev \
    device-tree-compiler openssl locales sudo && locale-gen en_US.UTF-8 && \
    useradd -m builder && install -d -o builder -g builder "$SDK_ROOT"
USER builder
WORKDIR /opt/luckfox-pico
RUN git init && git fetch --depth 1 https://github.com/LuckfoxTECH/luckfox-pico.git "$REV" && \
    git checkout --detach FETCH_HEAD && test "$(git rev-parse HEAD)" = "$REV" && \
    echo "dd87a8e6be69dffd43e96a168f3f786ea70eabe8598e60cf8d7e4dcb4006cebd  $CONFIG" | sha256sum -c - && \
    echo "146a12266d534a8e527535bc0da6a233b7de7052ec19601696734f8e435f765a  tools/linux/toolchain/$TC/bin/$TC-gcc" | sha256sum -c - && \
    test "$(tools/linux/toolchain/$TC/bin/$TC-gcc -dumpfullversion)" = 8.3.0
# Equivalent to the Ultra / eMMC / Buildroot IPC selection in build.sh lunch.
RUN ln -sfn "$CONFIG" .BoardConfig.mk && ./build.sh
# Keep Git identity, cross compiler, target sysroot and USB packaging inputs only.
RUN git config uploadpack.allowFilter true && \
    git clone --no-checkout --filter=blob:none --depth 1 "file://$SDK_ROOT" /tmp/sdk && \
    git -C /tmp/sdk remote remove origin && test "$(git -C /tmp/sdk rev-parse HEAD)" = "$REV" && \
    cp -a --parents .BoardConfig.mk "$CONFIG" "tools/linux/toolchain/$TC" \
      "$BR/host/arm-buildroot-linux-uclibcgnueabihf/sysroot/" "$BR/build/libcurl-8.4.0/COPYING" \
      output/out/media_out/ media/rga/out/ /tmp/sdk/

FROM base
COPY --chown=0:0 --from=sdk /tmp/sdk/ /opt/luckfox-pico/
WORKDIR /opt/inputs
COPY tools/tirtc_sources.py tools/linux_inputs.py tools/
COPY tools/firmware/lvgl_sources.json tools/firmware/
COPY net/rtc/sources.json net/rtc/
COPY port/linux/rv1106/tools/setup_sdk.py port/linux/rv1106/tools/
COPY port/linux/rv1106/third_party/firmware-baseline.json port/linux/rv1106/third_party/
ENV TIRTC_ARCHIVE=/opt/rtc/verified.tgz
# rockchip-rv1103-linux 2.3.0 is verified here and again against the release checkout.
RUN mkdir /opt/rtc && \
    archive="$(python3 tools/tirtc_sources.py fetch rockchip-rv1103-linux --dest /opt/rtc)" && \
    mv "$archive" "$TIRTC_ARCHIVE" && \
    rtc="$(PYTHONPATH=tools python3 -c 'from pathlib import Path; from linux_inputs import prepare_tirtc; print(prepare_tirtc(Path("/tmp/rtc")))')" && \
    python3 port/linux/rv1106/tools/setup_sdk.py --tirtc-dir "$rtc" && rm -r /tmp/rtc
WORKDIR /src
