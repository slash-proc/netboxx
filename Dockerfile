# netboxx in a container; "Running it" in README.md says how to use it.
FROM ubuntu:26.04 AS build
# Each compile job takes up to 2 GB of memory.
ARG JOBS=4
RUN apt-get update && apt-get install -qy --no-install-recommends g++-15 cmake ninja-build libssl-dev python3 ca-certificates \
    && rm -rf /var/lib/apt/lists/*
# Only what is compiled or installed: a change to the start script or the compose file compiles nothing again.
COPY CMakeLists.txt LICENSE LICENSE-APACHE NOTICE /src/
COPY generated /src/generated
COPY plugins /src/plugins
COPY python /src/python
COPY spec /src/spec
COPY src /src/src
COPY tests /src/tests
COPY web /src/web
# The libraries it builds on are fetched here and checked against the checksums in CMakeLists.txt.
RUN cmake -S /src -B /build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=gcc-15 -DCMAKE_CXX_COMPILER=g++-15 \
    && cmake --build /build -j "$JOBS" --target netboxx \
    && cmake --install /build --prefix /out --strip

FROM ubuntu:26.04
# git and ssh for data sources from Git; python3 for custom scripts, with the packages NetBox's scripts can count on; tzdata
# for the time_zone setting. The accounts ssh knows are netboxx (10001) and the base image's ubuntu (1000).
RUN apt-get update && apt-get install -qy --no-install-recommends libstdc++6 libssl3t64 ca-certificates tzdata git openssh-client \
        python3 python3-requests python3-yaml python3-jinja2 python3-netaddr \
    && rm -rf /var/lib/apt/lists/* \
    && groupadd -g 10001 netboxx && useradd -u 10001 -g 10001 -M -d /nonexistent -s /usr/sbin/nologin netboxx \
    && install -d -m 700 -o netboxx -g netboxx /etc/netboxx
# The program, its files and the licences, as "cmake --install" leaves them.
COPY --from=build /out/ /usr/local/
COPY --chmod=755 docker/start.sh /usr/local/bin/netboxx-start
COPY --chmod=644 docker/ssh.conf /etc/ssh/ssh_config.d/netboxx.conf
# Says which program this is, so that the start script sees an update.
RUN find /usr/local/bin/netboxx /usr/local/share/netboxx -type f -print0 | sort -z | xargs -0 sha256sum | sha256sum | cut -c1-16 > /usr/local/share/netboxx.version
# Inside the container it has to listen on all addresses; who reaches it is decided by the port that is published.
ENV NBX_LISTEN=0.0.0.0 NBX_PORT=8080
USER 10001:10001
WORKDIR /etc/netboxx
VOLUME /etc/netboxx
EXPOSE 8080
ENTRYPOINT ["netboxx-start"]
