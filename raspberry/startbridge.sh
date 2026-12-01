#!/bin/sh
exec "$(dirname "$0")/iq-test" --serve "$@"
