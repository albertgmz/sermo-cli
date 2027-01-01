# Vendored code

## mbedTLS 3.6.4 (`mbedtls/`)

Taken from the release tarball `mbedtls-3.6.4.tar.bz2`
(sha256 `ec35b18a6c593cf98c3e30db8b98ff93e8940a8c4e690e66b41dfc011d678110`).
Only `include/`, `library/*.c`, `library/*.h` and `LICENSE` are kept; sources are unmodified.

    tar -xjf mbedtls-3.6.4.tar.bz2
    cp -r mbedtls-3.6.4/include mbedtls-3.6.4/LICENSE mbedtls/
    cp mbedtls-3.6.4/library/*.[ch] mbedtls/library/
    rm mbedtls/include/CMakeLists.txt mbedtls/include/.gitignore

`mbedtls_config.h` (next to this file) replaces the default configuration through
`MBEDTLS_CONFIG_FILE`. The top-level Makefile compiles the sources into `libmbedcrypto.a`,
`libmbedx509.a` and `libmbedtls.a`; no CMake or network access is needed.
