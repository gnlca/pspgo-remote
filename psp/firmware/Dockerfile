# ARK-4's own toolchain (GCC 4.3.2, x86-64 Linux), so the result matches the official build.
# The build context is an ARK-4 checkout.
FROM debian:bookworm-slim
RUN apt-get update && apt-get install -y --no-install-recommends \
        make gcc libc6-dev python3 libarchive-tools libmpfr6 libgmp10 zlib1g \
    && ln -s libmpfr.so.6 /usr/lib/x86_64-linux-gnu/libmpfr.so.4 && rm -rf /var/lib/apt/lists/*
COPY contrib/PC/PSPSDK/pspdev.7z /tmp/
RUN bsdtar -C /usr/local -xf /tmp/pspdev.7z && rm /tmp/pspdev.7z
ENV PSPDEV=/usr/local/pspdev PATH=/usr/local/pspdev/bin:/usr/bin:/bin ARKROOT=/ark
WORKDIR /ark
