#!/bin/sh
# Build the channel DOL, and the test apps the Dolphin tests send, without
# devkitPro on this PC: in the devkitPro image, with Docker.
# usage: tools/docker_build.sh
set -e
cd "$(dirname "$0")/.."
docker run --rm -v "$PWD":/w -w /w -e OWNER="$(id -u):$(id -g)" devkitpro/devkitppc:20260503 bash -c '
	trap "chown -R $OWNER /w" EXIT
	set -e
	git config --global --add safe.directory /w
	echo "installing build tools in the container..."
	(apt-get update && apt-get install -y --no-install-recommends \
		gettext build-essential zlib1g-dev xxd python3) >/tmp/apt.log 2>&1 || { cat /tmp/apt.log; exit 1; }
	make -C wiipax
	make -j4 -C channel/channelapp channel EXTRA_CFLAGS=-Werror
	make -C tests/apps/netlog_app
	make -C tests/apps/agent_app'
sed -n 's/.*CHANNEL_BUILD_STR "\(.*\)"/built HBC \1: channel\/channelapp\/channelapp-channel.dol/p' channel/channelapp/build_tag.h
