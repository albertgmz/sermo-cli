# Vendored code

## mbedTLS 3.6.8 (`mbedtls/`)

Taken from the release tarball `mbedtls-3.6.8.tar.bz2`
(sha256 `bc54b818e87f49c0b3281dd85d24adaede0e63b4e822e3fbd49c005a38b9595b`).
Only `include/`, `library/*.c`, `library/*.h` and `LICENSE` are kept; sources are unmodified.

    tar -xjf mbedtls-3.6.8.tar.bz2
    cp -r mbedtls-3.6.8/include mbedtls-3.6.8/LICENSE mbedtls/
    cp mbedtls-3.6.8/library/*.[ch] mbedtls/library/
    rm mbedtls/include/CMakeLists.txt mbedtls/include/.gitignore

`mbedtls_config.h` (next to this file) replaces the default configuration through
`MBEDTLS_CONFIG_FILE`. The top-level Makefile compiles the sources into `libmbedcrypto.a`,
`libmbedx509.a` and `libmbedtls.a`; no CMake or network access is needed.
