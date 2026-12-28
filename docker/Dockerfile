# The crew server as a container. It holds the released Linux server as it is, nothing is compiled here:
#   docker build --build-arg BUILD=269 --build-arg VERSION=0.2.0 --build-arg SHA256=... docker
# SHA256 is the fingerprint of LobbyTapesServer-...-linux-x64.tar.gz, as in the release's update.json.
FROM ubuntu:24.04 AS get
ARG BUILD=269
ARG VERSION=0.2.0
ARG SHA256=e86e5e9acb8d62e9ed0aa0faf3042f49d7841c28714c718bcc0bc415a1764e03
RUN apt-get update -q && apt-get install -y -q --no-install-recommends curl ca-certificates
RUN curl -fsSL --retry 3 -o /s.tgz "https://github.com/YordalStun/Lobby-Tapes/releases/download/build-${BUILD}/LobbyTapesServer-${VERSION}-build${BUILD}-linux-x64.tar.gz" \
 && echo "${SHA256}  /s.tgz" | sha256sum -c - \
 && mkdir /server && tar xzf /s.tgz -C /server --strip-components=1

FROM ubuntu:24.04
ARG BUILD=269
LABEL org.opencontainers.image.title="Lobby Tapes server" org.opencontainers.image.version="build-${BUILD}" \
      org.opencontainers.image.source="https://github.com/YordalStun/Lobby-Tapes"
# ffmpeg makes shared videos smaller in the quiet hours. curl is for the health check and for updates.
RUN apt-get update -q && apt-get install -y -q --no-install-recommends ffmpeg libssl3t64 ca-certificates curl \
 && rm -rf /var/lib/apt/lists/*
COPY --from=get /server /opt/lobbytapes
COPY gl_server.sh /usr/local/bin/gl_server
RUN chmod 755 /usr/local/bin/gl_server /opt/lobbytapes/gl_server && mkdir /data && chown 1000:1000 /data
VOLUME /data
EXPOSE 8443/tcp 8443/udp
STOPSIGNAL SIGTERM
HEALTHCHECK --interval=60s --timeout=5s --start-period=30s \
  CMD curl -ksf -o /dev/null "https://127.0.0.1:${PORT:-8443}/join/hello"
ENTRYPOINT ["gl_server"]
