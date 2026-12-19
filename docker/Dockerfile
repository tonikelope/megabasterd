FROM ubuntu:24.04
ARG TARGETARCH
ADD https://github.com/kasmtech/KasmVNC/releases/download/v1.5.2/kasmvncserver_ubuntu_noble_1.5.2_${TARGETARCH}.deb /tmp/kasm.deb
RUN case "$TARGETARCH" in \
      amd64) sha=89a5d1fbe9e032b122202be158a2b25f15c97e0a5b8dcf92a5e6835c7b7b2acd ;; \
      arm64) sha=4d680f3d1eb77fb155ae67af7f9fa25d7fbd38a7f69ae146784c7f738e2eed1a ;; \
      *) exit 1 ;; esac && echo "$sha  /tmp/kasm.deb" | sha256sum -c - \
 && apt-get update && DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
    /tmp/kasm.deb openbox dbus-x11 gnome-keyring libgtk-3-0t64 libopengl0 libegl1 \
    libxkbcommon-x11-0 libxcb-cursor0 libxcb-icccm4 libxcb-keysyms1 libxcb-xinerama0 \
    libxcb-render-util0 pcmanfm xdg-utils file libglib2.0-bin adwaita-icon-theme shared-mime-info \
    libcrypto++8t64 libsodium23 libuv1t64 libicu74 libsecret-1-0 libsqlite3-0 libva-drm2 libpulse0 libasound2t64 \
    tzdata fonts-dejavu-core unzip x11-utils ca-certificates \
 && rm -rf /var/lib/apt/lists/* /tmp/kasm.deb
RUN --mount=type=bind,source=app.zip,target=/tmp/app.zip \
    unzip -q /tmp/app.zip -d /opt && mv /opt/MegaBasterd2-* /opt/app && chmod +x /opt/app/bin/megabasterd2 /opt/app/bin/media/ff* \
 && case "$TARGETARCH:$(od -An -tu2 -j18 -N2 /opt/app/bin/megabasterd2 | tr -d ' ')" in \
      amd64:62|arm64:183) ;; *) echo "Wrong app.zip for $TARGETARCH" >&2; exit 1 ;; esac
COPY firefox-paste.js /tmp/firefox-paste.js
RUN set -eu; ui=/usr/share/kasmvnc/www/assets/ui-DKMQOe2K.js; \
    echo "7f4a6878b8ce8d714869cd4c8fdd4dc4924e69904d613f7153d9515efae6e066  $ui" | sha256sum -c -; \
    sed -i 's/Nc()||ri()?o.initSetting("clipboard_seamless"/ri()?o.initSetting("clipboard_seamless"/;s/o.rfb.clipboardSeamless=o.getSetting/o.rfb.clipboardSeamless=!Nc()\&\&o.getSetting/' "$ui"; \
    cat /tmp/firefox-paste.js >> "$ui"
COPY rc.xml /etc/mb2.xml
COPY start.sh /opt/start.sh
USER ubuntu
ENV LANG=C.UTF-8 DISPLAY=:1 QT_QUICK_BACKEND=software XDG_RUNTIME_DIR=/tmp/mb2
ENTRYPOINT ["flock","-n","-F","/home/ubuntu/.container.lock","dbus-run-session","--","bash","/opt/start.sh"]
