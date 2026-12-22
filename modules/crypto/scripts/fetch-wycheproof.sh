#!/usr/bin/env bash
# Fetches the Wycheproof vectors used by test/wycheproof.js.
set -euo pipefail
cd "$( dirname "$0" )/.."
mkdir -p build/wycheproof
for name in x25519_test ed25519_test aes_gcm_test aes_cbc_pkcs5_test rsa_signature_2048_sha256_test rsa_pss_2048_sha256_mgf1_32_test rsa_oaep_2048_sha256_mgf1sha256_test; do
    curl -sfL "https://raw.githubusercontent.com/C2SP/wycheproof/main/testvectors_v1/$name.json" -o "build/wycheproof/$name.json"
done
