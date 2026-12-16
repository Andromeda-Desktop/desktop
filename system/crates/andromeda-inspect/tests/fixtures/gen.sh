#!/usr/bin/env bash
# Regenerates the certificate fixtures with the system openssl. Throwaway self-signed keys; the password of every
# PKCS#12 file is "campus-pass". Run from any directory; commit the output.
set -euo pipefail
cd "$(dirname "$0")"
pass=campus-pass
work=$(mktemp -d /var/tmp/inspect-fixtures.XXXXXX)
trap 'rm -rf "$work"' EXIT

cat >"$work/san.cnf" <<CNF
[req]
distinguished_name = dn
prompt = no
x509_extensions = ext
[dn]
CN = Ada Lovelace
emailAddress = ada@subject.example
[ext]
basicConstraints = critical,CA:FALSE
subjectAltName = email:ada@san.example
CNF
cat >"$work/upn.cnf" <<CNF
[req]
distinguished_name = dn
prompt = no
x509_extensions = ext
[dn]
CN = Grace Hopper
[ext]
basicConstraints = critical,CA:FALSE
subjectAltName = otherName:1.3.6.1.4.1.311.20.2.3;UTF8:grace@upn.example
CNF
cat >"$work/sam.cnf" <<CNF
[req]
distinguished_name = dn
prompt = no
x509_extensions = ext
[dn]
CN = Sam Subject
emailAddress = sam@subject.example
[ext]
basicConstraints = critical,CA:FALSE
CNF
cat >"$work/ca.cnf" <<CNF
[req]
distinguished_name = dn
prompt = no
x509_extensions = ext
[dn]
CN = Campus Root CA
O = Campus
[ext]
basicConstraints = critical,CA:TRUE
keyUsage = critical,keyCertSign,cRLSign
CNF

mk() { # name config
  openssl req -x509 -newkey rsa:2048 -nodes -keyout "$work/$1.key" -out "$work/$1.pem" -days 36500 \
    -set_serial 1 -config "$work/$2.cnf" 2>/dev/null
}
mk ada san
mk grace upn
mk ca ca
mk sam sam

cp "$work/ada.pem" cert.pem
openssl x509 -in "$work/ada.pem" -outform DER -out cert.der
cat "$work/ada.pem" "$work/ada.key" >cert-key.pem
cp "$work/ca.pem" ca.pem
cp "$work/grace.pem" upn.pem
cp "$work/sam.pem" subject-email.pem

openssl pkcs12 -export -inkey "$work/ada.key" -in "$work/ada.pem" -name ada -passout "pass:$pass" -out modern.p12
openssl pkcs12 -export -inkey "$work/ada.key" -in "$work/ada.pem" -name ada -passout "pass:$pass" \
  -legacy -out legacy.p12
openssl pkcs12 -export -inkey "$work/grace.key" -in "$work/grace.pem" -certfile "$work/ca.pem" -name grace \
  -passout "pass:$pass" -out chain.p12
chmod 644 ./*.p12
