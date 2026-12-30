# gcron in a distroless container: built statically against musl in Alpine,
# run from distroless/static (no shell and no libc; it has tzdata and a
# nonroot user). From the repository root:
#
#   docker build -f docker/gcron.Dockerfile -t gcron .
#   docker run --rm gcron                       # examples/crontab, UTC
#   docker run --rm -e TZ=Europe/London \
#       -v "$PWD/my.crontab:/etc/gcron/crontab:ro" gcron
#
# gcron announces jobs on stdout (see docker logs); it exits on SIGTERM,
# so docker stop is immediate.

FROM alpine:3.24 AS build
RUN apk add --no-cache build-base
WORKDIR /g
COPY Makefile ./
COPY src src
COPY lib lib
COPY tools tools
COPY examples/gcron.gx examples/
# objects copied from a host checkout were built against another libc
RUN rm -f src/*.o gxc && make gxc && \
	GXC=./gxc sh tools/gx build -static -o /gcron examples/gcron.gx

FROM gcr.io/distroless/static-debian13:nonroot
COPY --from=build /gcron /gcron
COPY examples/crontab /etc/gcron/crontab
ENTRYPOINT ["/gcron"]
CMD ["/etc/gcron/crontab"]
