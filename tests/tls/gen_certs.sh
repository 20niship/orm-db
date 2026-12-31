#!/bin/sh
# TLS テスト用の使い捨ての CA とサーバー証明書を作る。
# usage: gen_certs.sh <出力先> <subjectAltName (例: DNS:postgres, IP:127.0.0.1)>
set -eu
mkdir -p "$1"
cd "$1"
openssl req -x509 -newkey rsa:2048 -nodes -days 1 -subj /CN=orm-test-ca \
  -addext "basicConstraints=critical,CA:TRUE" -addext "keyUsage=critical,keyCertSign" \
  -keyout ca.key -out ca.pem
openssl req -newkey rsa:2048 -nodes -subj /CN=orm-test-server -keyout server.key -out server.csr
printf 'subjectAltName=%s\nextendedKeyUsage=serverAuth\nauthorityKeyIdentifier=keyid\n' "$2" >server.ext
openssl x509 -req -days 1 -in server.csr -CA ca.pem -CAkey ca.key -CAcreateserial -extfile server.ext -out server.pem
chmod 600 server.key
