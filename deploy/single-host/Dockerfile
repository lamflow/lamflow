FROM ubuntu:24.04

RUN apt-get update \
    && apt-get install -y --no-install-recommends ca-certificates libstdc++6 \
    && rm -rf /var/lib/apt/lists/* \
    && groupadd --system --gid 10001 lamflow \
    && useradd --system --uid 10001 --gid 10001 --home-dir /var/lib/lamflow --no-create-home --shell /usr/sbin/nologin lamflow \
    && install -d -o 10001 -g 10001 -m 0750 /var/lib/lamflow

COPY --chown=0:0 dist/lamflow /usr/local/bin/lamflow
COPY --chown=0:0 dist/kernels/ /usr/local/bin/kernels/

RUN chmod 0755 /usr/local/bin/lamflow /usr/local/bin/kernels \
    && rm -f /usr/local/bin/kernels/.gitkeep \
    && find /usr/local/bin/kernels -type f -exec chmod 0644 {} +

USER 10001:10001
WORKDIR /var/lib/lamflow

# LamFlow CLI handles both SIGTERM and SIGINT with graceful cancel() + shutdown().
STOPSIGNAL SIGTERM

ENTRYPOINT ["/usr/local/bin/lamflow"]
CMD ["run", "/etc/lamflow/graph.yaml", "--json"]
