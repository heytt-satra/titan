#!/bin/sh
set -eu
umask 077
if [ -e .env ]; then echo 'Keeping existing .env'; exit 0; fi
set -C
{
  printf 'ACCESS_KEY=titan%s\n' "$(openssl rand -hex 8)"
  printf 'SECRET_KEY=%s\n' "$(openssl rand -hex 32)"
  printf 'TITAN_CLUSTER_KEY=%s\n' "$(openssl rand -hex 32)"
} > .env
