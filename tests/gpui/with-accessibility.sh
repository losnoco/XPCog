#!/bin/sh
# usage: with-accessibility.sh <command> [arguments...]
#
# Runs a command on a session bus of its own on which accessibility is switched
# on, so that a program built on AccessKit builds its accessibility tree the
# way it would with a screen reader running.
#
# AccessKit's AT-SPI adapter does nothing until org.a11y.Status says that
# somebody is listening. The bus is private to this run -- the desktop's own
# session bus, and whether its user has a screen reader, are not touched -- and
# everything started on it is stopped again when the command ends.
#
# Exit status is the command's. Without dbus-run-session or the AT-SPI bus
# launcher the command still runs, with XPCOG_SELFTEST_ACCESSIBILITY unset, so
# the self-test reports the step as skipped rather than as passed.
set -u

if [ "${1:-}" = "--inside" ]; then
    shift
    # The accessibility bus is this bus. at-spi-bus-launcher would start a
    # second one, and where dbus-broker is installed it starts it through
    # systemd, which a bare dbus-run-session does not have; AT_SPI_BUS_ADDRESS
    # is how both AT-SPI and AccessKit are told to look elsewhere. The launcher
    # is still what answers org.a11y.Status, and the registry is what an
    # application registers with.
    AT_SPI_BUS_ADDRESS=$DBUS_SESSION_BUS_ADDRESS
    export AT_SPI_BUS_ADDRESS
    registry=
    for candidate in /usr/lib/at-spi2-registryd /usr/libexec/at-spi2-registryd \
                     /usr/lib/at-spi2-core/at-spi2-registryd; do
        [ -x "$candidate" ] && registry=$candidate && break
    done
    started=
    if [ -n "$registry" ]; then
        "$registry" >/dev/null 2>&1 &
        started=$!
    fi
    # Asking for the property starts org.a11y.Bus by its service file.
    if [ -n "$registry" ] &&
       gdbus call --session --dest org.a11y.Bus --object-path /org/a11y/bus \
            --method org.freedesktop.DBus.Properties.Set \
            org.a11y.Status IsEnabled '<true>' >/dev/null 2>&1; then
        XPCOG_SELFTEST_ACCESSIBILITY=1
        export XPCOG_SELFTEST_ACCESSIBILITY
    else
        echo "with-accessibility: no AT-SPI registry or bus launcher; running without" >&2
    fi
    "$@"
    status=$?
    [ -n "$started" ] && kill "$started" 2>/dev/null
    # Whatever else came onto the bus was started for this run -- the bus
    # launcher, and the desktop portal a file dialog's library asks for -- and
    # some of it does not leave when the bus does.
    for name in $(gdbus call --session --dest org.freedesktop.DBus \
                      --object-path /org/freedesktop/DBus \
                      --method org.freedesktop.DBus.ListNames 2>/dev/null |
                  tr -d "[]()',\"" ); do
        case $name in
            :*) ;;
            *) continue ;;
        esac
        pid=$(gdbus call --session --dest org.freedesktop.DBus \
                  --object-path /org/freedesktop/DBus \
                  --method org.freedesktop.DBus.GetConnectionUnixProcessID "$name" 2>/dev/null |
              tr -cd '0-9 ' | awk '{print $NF}')
        [ -n "$pid" ] && [ "$pid" != "$$" ] && kill "$pid" 2>/dev/null
    done
    exit $status
fi

if command -v dbus-run-session >/dev/null 2>&1 && command -v gdbus >/dev/null 2>&1; then
    exec dbus-run-session -- "$0" --inside "$@"
fi
echo "with-accessibility: no dbus-run-session or gdbus; running without" >&2
exec "$@"
