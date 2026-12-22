#!/bin/sh
# A private working copy for one person or agent: tools/agent_copy.sh NAME
# Everyone shares through the repository build/copies/hub.git; the copy is build/copies/NAME, already set up to build.
set -eu
cd "$(dirname "$0")/.."
main=$PWD; at=$main/build/copies/$1
git clone -q build/copies/hub.git "$at"
cd "$at"
git config user.name "$1"; git config user.email "$1@localhost"; git config pull.rebase true
echo /reference >> .git/info/exclude
ln -s "$main/reference" reference
cp "$main/dev/netbox-ref/.env" dev/netbox-ref/.env
mkdir -p build/dev; cp -r "$main/build/third_party" build/dev/
