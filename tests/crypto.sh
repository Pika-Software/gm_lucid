#!/bin/sh
# The tests of modules/crypto with the native code. Usage: crypto.sh <crypto_test>. Skipped ( 77 ) without what they need.
CRYPTO_TEST=$( realpath "$1" )
export CRYPTO_TEST
cd "$( dirname "$0" )/../modules/crypto" || exit 1
command -v node >/dev/null && [ -d build/wycheproof ] && [ -d build/argon2 ] || exit 77
log=$( mktemp -d )
for test in kat rfc scrypt wycheproof rsa; do
    { node --require ../../tests/crypto_native.cjs "test/$test.js" >"$log/$test" 2>&1 || echo "$test" >>"$log/failed"; } &
done
wait
tail -n 3 "$log"/[krsw]*
[ ! -e "$log/failed" ]
status=$?
rm -r "$log"
exit $status
