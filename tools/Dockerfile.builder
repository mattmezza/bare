FROM alpine@sha256:469c9ea410b9215eaee7976ba6c0639039b444be8e5d638f7abbada189971eb2
RUN apk add --no-cache build-base cmake patch pkgconf python3 nodejs npm \
    openssl-dev=3.5.10-r0 openssl-libs-static=3.5.10-r0 binutils file
