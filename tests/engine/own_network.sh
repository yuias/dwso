#!/bin/sh
# Runs a test program in a network namespace of its own, where the loopback interface is the only one.
#
# WSL can send what goes to 127.0.0.1 through a virtual network adapter (the networking mode "consomme" does),
# and that path now and then resets a connection or closes it before the first byte. In a namespace, 127.0.0.1
# behaves as on any Linux.

if unshare --map-root-user --net true 2>/dev/null; then
    exec unshare --map-root-user --net sh -c 'ip link set lo up && exec "$@"' sh "$@"
fi
echo "own_network.sh: cannot create a network namespace, using the network of the system" >&2
exec "$@"
