// RSA: Wycheproof ( PKCS#1 v1.5 verify, PSS verify, OAEP decrypt ) and cross-checks with node's crypto ( OpenSSL ) in both directions, key generation.
const fs = require( "fs" );
const crypto = require( "crypto" );
const mod = new WebAssembly.Module( fs.readFileSync( "dist/crypto.wasm" ) );

function job( name, input, ...args ) {
  const x = new WebAssembly.Instance( mod ).exports;
  const ptr = x.prepare( input.length );
  new Uint8Array( x.memory.buffer, ptr, input.length ).set( input );
  const status = x[ name ]( ptr, ...args );
  const out = status === 0 ? Buffer.from( new Uint8Array( x.memory.buffer, x.output_ptr(), x.output_len() ) ) : null;
  return { status, out };
}

let ok = 0, bad = 0;
function expect( cond, label ) { if ( cond ) ok++; else { bad++; console.log( "BAD", label ); } }

const strip = b => { let i = 0; while ( i < b.length - 1 && b[ i ] === 0 ) i++; return b.subarray( i ); };
const fromHex = h => strip( Buffer.from( h.length % 2 ? "0" + h : h, "hex" ) );
const fromB64 = s => strip( Buffer.from( s, "base64url" ) );
const bitLength = n => ( n.length - 1 ) * 8 + ( 32 - Math.clz32( n[ 0 ] ) );
const hashes = [ [ "sha256", 0 ], [ "sha384", 1 ], [ "sha512", 2 ] ];
const digest = ( name, msg ) => crypto.createHash( name ).update( msg ).digest();

function privateParts( key ) { // key: { n, p, q, dp, dq, qi }
  const input = Buffer.concat( [ key.p, key.q, key.dp, key.dq, key.qi ] );
  return { input, args: [ bitLength( key.n ), key.p.length, key.q.length, key.dp.length, key.dq.length, key.qi.length ] };
}

function sign( kind, key, hashId, msg, hashName, extra = {} ) {
  const { input, args } = privateParts( key );
  const d = digest( hashName, msg );
  if ( kind === "pkcs1" ) return job( "rsa_pkcs1_sign", Buffer.concat( [ input, d ] ), ...args, hashId );
  const seed = extra.seed || crypto.randomBytes( 32 );
  return job( "rsa_pss_sign", Buffer.concat( [ input, d, seed ] ), ...args, hashId, extra.salt ?? d.length, seed.length );
}

// ---- Wycheproof ----
function wycheproof( file, run ) {
  const data = JSON.parse( fs.readFileSync( "build/wycheproof/" + file + ".json" ) );
  let count = 0;
  for ( const group of data.testGroups ) for ( const t of group.tests ) { count++; run( group, t ); }
  console.log( file + ":", count, "vectors" );
}

wycheproof( "rsa_signature_2048_sha256_test", ( g, t ) => {
  const n = fromHex( g.publicKey.modulus ), e = fromHex( g.publicKey.publicExponent ), sig = Buffer.from( t.sig, "hex" );
  if ( sig.length > 1024 ) { expect( t.result !== "valid", "pkcs1 tc" + t.tcId + " long" ); return; }
  const r = job( "rsa_pkcs1_verify", Buffer.concat( [ n, e, sig, digest( "sha256", Buffer.from( t.msg, "hex" ) ) ] ), n.length, e.length, sig.length, 0 );
  if ( t.result !== "acceptable" ) expect( ( r.status === 0 ) === ( t.result === "valid" ), "pkcs1 tc" + t.tcId + " " + t.comment + " " + t.flags + " " + t.result + " status " + r.status );
} );

wycheproof( "rsa_pss_2048_sha256_mgf1_32_test", ( g, t ) => {
  const n = fromHex( g.publicKey.modulus ), e = fromHex( g.publicKey.publicExponent ), sig = Buffer.from( t.sig, "hex" );
  const r = job( "rsa_pss_verify", Buffer.concat( [ n, e, sig, digest( "sha256", Buffer.from( t.msg, "hex" ) ) ] ), n.length, e.length, sig.length, 0, g.sLen );
  if ( t.result !== "acceptable" ) expect( ( r.status === 0 ) === ( t.result === "valid" ), "pss tc" + t.tcId + " " + t.comment + " " + t.flags + " " + t.result + " status " + r.status );
} );

wycheproof( "rsa_oaep_2048_sha256_mgf1sha256_test", ( g, t ) => {
  const k = g.privateKey;
  const key = { n: fromHex( k.modulus ), p: fromHex( k.prime1 ), q: fromHex( k.prime2 ), dp: fromHex( k.exponent1 ), dq: fromHex( k.exponent2 ), qi: fromHex( k.coefficient ) };
  const { input, args } = privateParts( key );
  const label = Buffer.from( t.label, "hex" ), ct = Buffer.from( t.ct, "hex" );
  const r = job( "rsa_oaep_decrypt", Buffer.concat( [ input, label, ct ] ), ...args, 0, label.length, ct.length );
  if ( t.result === "valid" ) expect( r.status === 0 && r.out.toString( "hex" ) === t.msg, "oaep tc" + t.tcId + " " + t.comment + " " + t.flags );
  else if ( t.result === "invalid" ) expect( r.status !== 0, "oaep tc" + t.tcId + " " + t.comment + " " + t.flags + " must fail" );
} );

// ---- node cross-checks, 2048 bit key ----
const pair = crypto.generateKeyPairSync( "rsa", { modulusLength: 2048 } );
const jwk = pair.privateKey.export( { format: "jwk" } );
const key = { n: fromB64( jwk.n ), e: fromB64( jwk.e ), p: fromB64( jwk.p ), q: fromB64( jwk.q ), dp: fromB64( jwk.dp ), dq: fromB64( jwk.dq ), qi: fromB64( jwk.qi ) };
const message = Buffer.from( "Dreamwork crypto worklet" );

for ( const [ name, id ] of hashes ) {
  // PKCS#1 v1.5 is deterministic: byte for byte the same as OpenSSL
  const theirs = crypto.sign( name, message, pair.privateKey );
  const mine = sign( "pkcs1", key, id, message, name );
  expect( mine.status === 0 && mine.out.equals( theirs ), "pkcs1 sign " + name + " equals openssl" );
  const verified = job( "rsa_pkcs1_verify", Buffer.concat( [ key.n, key.e, theirs, digest( name, message ) ] ), key.n.length, key.e.length, theirs.length, id );
  expect( verified.status === 0, "pkcs1 verify " + name + " openssl signature" );
  const tampered = Buffer.from( theirs ); tampered[ 10 ] ^= 1;
  expect( job( "rsa_pkcs1_verify", Buffer.concat( [ key.n, key.e, tampered, digest( name, message ) ] ), key.n.length, key.e.length, tampered.length, id ).status !== 0, "pkcs1 verify " + name + " tampered" );

  // PSS: ours verified by node, node's verified by ours, salt length = digest length
  const dlen = digest( name, message ).length;
  const pss = sign( "pss", key, id, message, name );
  expect( pss.status === 0 && crypto.verify( name, message, { key: pair.publicKey, padding: crypto.constants.RSA_PKCS1_PSS_PADDING, saltLength: dlen }, pss.out ), "pss sign " + name + " verified by openssl" );
  const nodePss = crypto.sign( name, message, { key: pair.privateKey, padding: crypto.constants.RSA_PKCS1_PSS_PADDING, saltLength: dlen } );
  expect( job( "rsa_pss_verify", Buffer.concat( [ key.n, key.e, nodePss, digest( name, message ) ] ), key.n.length, key.e.length, nodePss.length, id, dlen ).status === 0, "pss verify " + name + " openssl signature" );
  const zero = sign( "pss", key, id, message, name, { salt: 0 } );
  expect( zero.status === 0 && crypto.verify( name, message, { key: pair.publicKey, padding: crypto.constants.RSA_PKCS1_PSS_PADDING, saltLength: 0 }, zero.out ), "pss sign " + name + " salt 0" );

  // OAEP, the hash of the label and of MGF1 is the same
  const seed = crypto.randomBytes( 32 );
  const enc = job( "rsa_oaep_encrypt", Buffer.concat( [ key.n, key.e, Buffer.from( "label" ), message, seed ] ), key.n.length, key.e.length, 5, message.length, id, seed.length );
  const back = enc.status === 0 && crypto.privateDecrypt( { key: pair.privateKey, padding: crypto.constants.RSA_PKCS1_OAEP_PADDING, oaepHash: name, oaepLabel: Buffer.from( "label" ) }, enc.out );
  expect( enc.status === 0 && message.equals( back ), "oaep encrypt " + name + " decrypted by openssl" );
  const theirsCt = crypto.publicEncrypt( { key: pair.publicKey, padding: crypto.constants.RSA_PKCS1_OAEP_PADDING, oaepHash: name, oaepLabel: Buffer.from( "label" ) }, message );
  const { input, args } = privateParts( key );
  const dec = job( "rsa_oaep_decrypt", Buffer.concat( [ input, Buffer.from( "label" ), theirsCt ] ), ...args, id, 5, theirsCt.length );
  expect( dec.status === 0 && dec.out.equals( message ), "oaep decrypt " + name + " openssl ciphertext" );
  const wrongLabel = job( "rsa_oaep_decrypt", Buffer.concat( [ input, Buffer.from( "other" ), theirsCt ] ), ...args, id, 5, theirsCt.length );
  expect( wrongLabel.status !== 0, "oaep decrypt " + name + " wrong label" );
}

// ---- key generation ----
for ( const bits of [ 1024, 2048 ] ) {
  const t0 = process.hrtime.bigint();
  const entropy = crypto.randomBytes( 48 );
  const r = job( "rsa_keygen", entropy, entropy.length, bits, 65537 );
  const ms = Number( process.hrtime.bigint() - t0 ) / 1e6;
  expect( r.status === 0, "keygen " + bits + " status " + r.status );
  if ( r.status !== 0 ) continue;
  const lens = [ 0, 1, 2, 3, 4, 5, 6 ].map( i => r.out.readUInt32BE( i * 4 ) );
  let at = 28; const parts = lens.map( l => { const b = r.out.subarray( at, at + l ); at += l; return b; } );
  const [ p, q, dp, dq, qi, n, e ] = parts;
  expect( bitLength( strip( n ) ) === bits && e.equals( Buffer.from( [ 1, 0, 1 ] ) ), "keygen " + bits + " size and exponent" );
  const generated = { n: strip( n ), e: strip( e ), p, q, dp, dq, qi };
  const signature = sign( "pkcs1", generated, 0, message, "sha256" );
  const nodeKey = crypto.createPublicKey( { key: { kty: "RSA", n: n.toString( "base64url" ), e: e.toString( "base64url" ) }, format: "jwk" } );
  expect( signature.status === 0 && crypto.verify( "sha256", message, nodeKey, signature.out ), "keygen " + bits + " key signs, openssl verifies" );
  console.log( "keygen", bits, "bits:", ms.toFixed( 0 ), "ms" );
}

console.log( ok, "ok,", bad, "bad" );
process.exit( bad ? 1 : 0 );
