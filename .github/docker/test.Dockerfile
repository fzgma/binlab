# syntax=docker/dockerfile:1
ARG BASE_IMAGE
FROM ${BASE_IMAGE}
COPY scripts/prepare-linux-runtime.sh /opt/binlab/prepare-linux-runtime.sh
RUN bash /opt/binlab/prepare-linux-runtime.sh
WORKDIR /workspace
