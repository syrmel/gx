# make check-musl (tests/musl.sh) runs G's tests in this image: musl
# instead of glibc, and BusyBox's sh, grep, awk, sed and diff instead of
# GNU's, which also keeps the test scripts portable. Only what the tests
# need is added: build-base (cc, make), python3 (check-decimal), curl
# (check-httpd), tcc and its libtcc1.a (tests under tcc), git (doclinks and licence list
# the tracked files) and valgrind (check-net-valgrind: the datagram code's reads of memory
# never written, against musl's libc). The tests run as an ordinary user, as on a workstation.

FROM alpine:3.24
RUN apk add --no-cache build-base python3 curl tcc tcc-libs-static git valgrind && adduser -D g
USER g
WORKDIR /home/g/g
# the context is the checkout, less what .dockerignore leaves out (objects
# and binaries built against the host's libc)
COPY --chown=g:g . .
# the checkout has no .git here (.dockerignore): a one-commit repo gives git ls-files
# the same file list
RUN git init -q && git add -A && git -c user.name=g -c user.email=g@localhost commit -q -m image
