# Compile against the same Elixir and OTP versions as the pinned compiler.
FROM hexpm/elixir@sha256:8c1b44690f7b337328869b7bcfa5b5ecc816d63f8cca57467177b6d84cca8565 AS elixir-build
RUN apt-get update && apt-get install -y --no-install-recommends build-essential && \
    rm -rf /var/lib/apt/lists/*
COPY elixir-source/ /opt/elixir-source/
WORKDIR /opt/elixir-source
RUN make -j2 compile && make install && \
    elixir -e 'unless System.version() == "1.21.0-dev", do: System.halt(1)'

# Cargo builds libbeam's bundle and the native host links it (RFD0009), on
# the base the host runs on, so it links the same C library.
FROM hexpm/elixir@sha256:8c1b44690f7b337328869b7bcfa5b5ecc816d63f8cca57467177b6d84cca8565 AS native
RUN apt-get update && apt-get install -y --no-install-recommends build-essential ca-certificates curl && \
    rm -rf /var/lib/apt/lists/*
ARG RUST_VERSION=1.100.0
RUN curl --proto '=https' --tlsv1.2 -fsSL https://sh.rustup.rs | \
    sh -s -- -y --profile minimal --default-toolchain "$RUST_VERSION" --no-modify-path
ENV PATH=/root/.cargo/bin:$PATH
WORKDIR /build/midgard
COPY midgard-source/ ./
RUN apps/libbeam_elixir/native/build.sh && \
    cp apps/libbeam_elixir/priv/libbeam_host /build/libbeam_host

FROM hexpm/elixir@sha256:8c1b44690f7b337328869b7bcfa5b5ecc816d63f8cca57467177b6d84cca8565
COPY --from=elixir-build /usr/local/lib/elixir/ /usr/local/lib/elixir/
WORKDIR /opt/midgard
COPY midgard-source/ ./
COPY --from=native /build/libbeam_host /opt/midgard/apps/libbeam_elixir/priv/libbeam_host
ARG MIDGARD_SOURCE_COMMIT
ENV MIDGARD_SOURCE_COMMIT=${MIDGARD_SOURCE_COMMIT} MIX_ENV=prod
RUN mix local.hex --force && mix deps.get && mix compile && \
    test -x apps/libbeam_elixir/priv/libbeam_host

# This image is only a native-host staging milestone. The existing application
# binds loopback and cannot compile uploads here: no Docker daemon is included.
EXPOSE 4000
CMD ["mix", "run", "--no-halt"]
