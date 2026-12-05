FROM ubuntu:24.04
ENV DEBIAN_FRONTEND=noninteractive
RUN apt-get update && apt-get install -y \
    build-essential clang flex bison g++ gawk gcc-multilib g++-multilib gettext git \
    libncurses-dev libssl-dev python3-setuptools python3-dev python3-pyelftools rsync unzip \
    zlib1g-dev file wget swig time sudo locales libelf-dev zstd \
 && locale-gen en_US.UTF-8 && apt-get clean && rm -rf /var/lib/apt/lists/*
RUN userdel -r ubuntu 2>/dev/null || true; useradd -m -u 1000 builder
ENV LC_ALL=en_US.UTF-8 LANG=en_US.UTF-8
USER builder
WORKDIR /build
