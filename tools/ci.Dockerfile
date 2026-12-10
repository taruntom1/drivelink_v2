# Prebuilt Ubuntu CI images: ubuntu:<RELEASE> plus a tools/setup_linux.sh profile.
# Built with tools/ as the context; tagged by tools/validate.py --ci-images.
ARG RELEASE=26.04
FROM ubuntu:${RELEASE}
ARG PROFILE=base
COPY setup_linux.sh /tmp/setup_linux.sh
RUN sh /tmp/setup_linux.sh "$PROFILE" \
    && rm -rf /tmp/setup_linux.sh /var/lib/apt/lists/*
