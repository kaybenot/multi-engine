# syntax=docker/dockerfile:1
# The dedicated server image (docs/design/server-image.md): the engine's Linux server without a game. A game's server
# build (Builds/<Platform>/<Game>Server, of any platform) is mounted or copied to /game; what the server writes goes to
# /data. The build context is an installed engine (an unpacked release archive); build it with scripts/docker/build.sh,
# which reads the .NET version the engine's C# asks for.
ARG DOTNET_VERSION
FROM mcr.microsoft.com/dotnet/runtime:${DOTNET_VERSION} AS dotnet

# The engine's files a server needs: everything but the editor's libraries, the shaders and client-only audio
FROM ubuntu:24.04 AS engine
ARG TARGETARCH
COPY . /in
RUN set -eu; \
    case "$TARGETARCH" in amd64) rid=linux-x64 ;; arm64) rid=linux-arm64 ;; *) echo "no server for $TARGETARCH"; exit 1 ;; esac; \
    mkdir -p /out/Managed /out/licenses; \
    cd /in/bin; \
    cp -a GameServer lib*.so* /out/; \
    rm -f /out/*.editor.so /out/libme.editor.so /out/libphonon.so* /out/libme.audio.steamaudio.so; \
    cp -r managed/Database /out/Managed/Database; \
    find /out/Managed/Database/runtimes -mindepth 1 -maxdepth 1 ! -name "$rid" -exec rm -r {} +; \
    find /out -name '*.pdb' -delete; \
    cp -r /in/LICENSE /in/THIRD_PARTY_NOTICES.md /in/licenses/. /out/licenses/; \
    if ldd /out/GameServer /out/*.so | grep 'not found'; then echo "a library the server needs is missing"; exit 1; fi

# The distribution the release is built on (.github/workflows/release.yml): its glibc and libstdc++ fit
FROM ubuntu:24.04
ARG ENGINE_VERSION
LABEL org.opencontainers.image.title="Multi Engine server" \
      org.opencontainers.image.description="Dedicated server of games made with Multi Engine: put a game's server build in /game" \
      org.opencontainers.image.source="https://github.com/kaybenot/multi-engine" \
      org.opencontainers.image.licenses="LicenseRef-MultiEngine" \
      org.opencontainers.image.version="${ENGINE_VERSION}"
# ICU, OpenSSL, certificates and time zones: what .NET uses (text, TLS to databases and sign-in services, dates)
RUN apt-get update \
    && apt-get install -y --no-install-recommends ca-certificates libicu74 libssl3t64 libstdc++6 tini tzdata \
    && rm -rf /var/lib/apt/lists/* \
    && groupadd --gid 1654 server && useradd --uid 1654 --gid 1654 --no-create-home --shell /usr/sbin/nologin server \
    && install -d -o server -g server /data /server && mkdir /game
COPY --from=dotnet /usr/share/dotnet /usr/share/dotnet
COPY --from=engine /out /opt/multi-engine
COPY --from=scripts --chmod=755 entrypoint.sh /usr/local/bin/multi-engine-server
ENV ME_ENGINE_VERSION=${ENGINE_VERSION} DOTNET_ROOT=/usr/share/dotnet
USER 1654:1654
WORKDIR /server
VOLUME /data
# the game's port over UDP (Project Settings > Network, server.json); browsers over WebSocket
EXPOSE 7777/udp 7778/tcp
ENTRYPOINT ["tini", "--", "multi-engine-server"]
