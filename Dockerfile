# Build bb10_kexec inside a container that has the BlackBerry 10 Native SDK.
# The BB10 NDK (QNX 8.0.0 EABI toolchain) is proprietary and not redistributable, so
# it is NOT downloaded here. Put your own copy in ./ndk/ (the folder that contains
# bbndk-env_10_3_1_995.sh and host_10_3_1_12/) before building:
#   docker build -t bb10kexec . && docker run --rm -v "$PWD/build:/out" bb10kexec
FROM ubuntu:22.04
RUN dpkg --add-architecture i386 && apt-get update && \
    apt-get install -y make file binutils gcc libc6:i386 libstdc++6:i386 zlib1g:i386 && rm -rf /var/lib/apt/lists/*
COPY ndk/ /opt/bbndk/
COPY . /work
WORKDIR /work
CMD bash -c 'source $(ls /opt/bbndk/bbndk-env*.sh | head -1) && make kexec && cp build/bb10_kexec /out/'
