#!/bin/sh
# Build a small Ubuntu ARM64 userspace in a disposable container.
set -eu
export DEBIAN_FRONTEND=noninteractive
apt-get -qq update >&2
apt-get -qq install -y --no-install-recommends python3-numpy nodejs cpio iproute2 >&2
cp /work/service.py /work/service.js /work/client.py /srv/
cp /work/init /init
chmod 755 /init
python3 -c 'import numpy, sqlite3; print(numpy.__version__)' >&2
node /srv/service.js 7 >&2
# Keep shared libraries and packages, omitting package-manager caches and docs.
find usr/lib -type d -name __pycache__ -prune -exec rm -rf {} +
set -- init dev proc sys tmp run srv etc lib bin sbin usr/sbin usr/lib usr/share/nodejs usr/bin/python3 usr/bin/python3.12 usr/bin/node usr/bin/dash usr/bin/sh usr/bin/mount usr/bin/ip
find "$@" -xdev -print 2>/dev/null | grep -vE '^(dev|sys|proc)/' | cpio -o -H newc | gzip -1
