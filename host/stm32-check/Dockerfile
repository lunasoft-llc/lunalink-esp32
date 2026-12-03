FROM debian:trixie-slim
RUN apt-get update \
 && apt-get install -y --no-install-recommends gcc-arm-none-eabi libnewlib-arm-none-eabi libmbedtls-dev \
 && rm -rf /var/lib/apt/lists/*
