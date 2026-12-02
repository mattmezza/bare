FROM alpine@sha256:469c9ea410b9215eaee7976ba6c0639039b444be8e5d638f7abbada189971eb2
RUN apk add --no-cache build-base cmake patch pkgconf python3 nodejs npm \
    openssl-dev=3.5.10-r0 openssl-libs-static=3.5.10-r0 binutils file

ARG BARE_IMAGES=0
RUN if [ "$BARE_IMAGES" = 1 ]; then apk add --no-cache \
    libpng-dev=1.6.59-r0 libpng-static=1.6.59-r0 libjpeg-turbo-dev=3.1.2-r0 libjpeg-turbo-static=3.1.2-r0 zlib-static=1.4-r0; fi
