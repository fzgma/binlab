# syntax=docker/dockerfile:1
FROM quay.io/pypa/manylinux_2_28_x86_64
ARG ENVIRONMENT_REFRESH=manual
RUN test -n "$ENVIRONMENT_REFRESH" \
    && dnf install -y gcc-toolset-15-gcc gcc-toolset-15-gcc-c++ \
        gcc-toolset-15-libstdc++-devel gcc-toolset-15-binutils \
        curl tar gzip bzip2 make perl-core pkgconf-pkg-config glibc-langpack-en \
    && dnf clean all
ENV PATH="/opt/python/cp312-cp312/bin:${PATH}"
RUN python -m pip install --no-cache-dir --disable-pip-version-check cmake==3.31.6 ninja==1.11.1.3
COPY scripts/setup-gcc.sh scripts/linux-deps.env scripts/prepare-linux-deps.sh /opt/binlab/environment/
RUN bash /opt/binlab/environment/prepare-linux-deps.sh
ENV BINLAB_DEPS_PREFIX=/opt/binlab/deps
WORKDIR /workspace
