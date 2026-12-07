#!/bin/sh
# One-time: create an RSA-2048 debug signing key + self-signed cert (DER).
set -e
d=${1:-keys}
mkdir -p "$d"
openssl genpkey -algorithm RSA -pkeyopt rsa_keygen_bits:2048 -outform DER -out "$d/debug.key"
openssl req -x509 -new -key "$d/debug.key" -keyform DER -outform DER -out "$d/debug.crt" \
    -days 10000 -subj "/CN=capk debug" -sha256
echo "created $d/debug.key and $d/debug.crt"
