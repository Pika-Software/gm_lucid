// Wycheproof ( C2SP ) vectors for the curves, fetched into build/wycheproof by scripts/fetch-wycheproof.sh.
const fs = require( "fs" );
const mod = new WebAssembly.Module( fs.readFileSync( "dist/crypto.wasm" ) );
const fromHex = h => Buffer.from( h, "hex" );
const hex = b => Buffer.from( b ).toString( "hex" );

function job( name, input, ...args ) {
  const x = new WebAssembly.Instance( mod ).exports;
  const ptr = x.prepare( input.length );
  new Uint8Array( x.memory.buffer, ptr, input.length ).set( input );
  const status = x[ name ]( ptr, ...args );
  const out = status === 0 ? hex( new Uint8Array( x.memory.buffer, x.output_ptr(), x.output_len() ) ) : null;
  return { status, out };
}

let ok = 0, bad = 0;
function expect( cond, label ) { if ( cond ) ok++; else { bad++; console.log( "BAD", label ); } }

// X25519: valid -> same shared secret, acceptable -> same shared secret or a refusal, invalid -> never the listed secret
const x = JSON.parse( fs.readFileSync( "build/wycheproof/x25519_test.json" ) );
let xCount = 0;
for ( const group of x.testGroups ) for ( const t of group.tests ) {
  xCount++;
  const priv = fromHex( t.private ), pub = fromHex( t.public );
  if ( priv.length !== 32 || pub.length !== 32 ) { expect( t.result !== "valid", "x25519 tc" + t.tcId + " length" ); continue; }
  const r = job( "x25519_shared", Buffer.concat( [ priv, pub ] ) );
  if ( t.result === "valid" ) expect( r.out === t.shared, "x25519 tc" + t.tcId + " " + t.comment + " got " + r.out );
  else if ( t.result === "acceptable" ) expect( r.status !== 0 || r.out === t.shared, "x25519 tc" + t.tcId + " " + t.comment );
  else expect( r.status !== 0 || r.out !== t.shared, "x25519 tc" + t.tcId + " " + t.comment );
}
console.log( "x25519:", xCount, "vectors" );

// Ed25519: public key from the group, signature verify with the message
const e = JSON.parse( fs.readFileSync( "build/wycheproof/ed25519_test.json" ) );
let eCount = 0, rejected = 0, acceptable = 0;
for ( const group of e.testGroups ) for ( const t of group.tests ) {
  eCount++;
  const pk = fromHex( group.publicKey.pk ), msg = fromHex( t.msg ), sig = fromHex( t.sig );
  if ( sig.length !== 64 ) { expect( t.result === "invalid", "ed25519 tc" + t.tcId + " length" ); continue; }
  if ( t.result === "acceptable" ) rejected += job( "ed25519_verify", Buffer.concat( [ pk, sig, msg ] ), msg.length ).status === 0 ? 0 : 1, acceptable++;
  const r = job( "ed25519_verify", Buffer.concat( [ pk, sig, msg ] ), msg.length );
  if ( t.result !== "acceptable" ) expect( ( r.status === 0 ) === ( t.result === "valid" ), "ed25519 tc" + t.tcId + " " + t.comment + " " + t.flags + " result " + t.result + " status " + r.status );
}
console.log( "ed25519 verify:", eCount, "vectors,", acceptable, "acceptable ones ( rejected:", rejected, ")" );

// RFC 8032 7.1 test 1 and 2: public key from the seed, deterministic signature
const rfc = [
  { seed: "9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60", pub: "d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a", msg: "", sig: "e5564300c360ac729086e2cc806e828a84877f1eb8e5d974d873e065224901555fb8821590a33bacc61e39701cf9b46bd25bf5f0595bbe24655141438e7a100b" },
  { seed: "4ccd089b28ff96da9db6c346ec114e0f5b8a319f35aba624da8cf6ed4fb8a6fb", pub: "3d4017c3e843895a92b70aa74d1b7ebc9c982ccf2ec4968cc0cd55f12af4660c", msg: "72", sig: "92a009a9f0d4cab8720e820b5f642540a2b27b5416503f8fb3762223ebdb69da085ac1e43e15996e458f3613d0f11d8c387b2eaeb4302aeeb00d291612bb0c00" }
];
for ( const v of rfc ) {
  expect( job( "ed25519_public", fromHex( v.seed ) ).out === v.pub, "rfc8032 public " + v.seed.slice( 0, 8 ) );
  expect( job( "ed25519_sign", Buffer.concat( [ fromHex( v.seed ), fromHex( v.msg ) ] ), v.msg.length / 2 ).out === v.sig, "rfc8032 sign " + v.seed.slice( 0, 8 ) );
}
// RFC 7748 6.1 Diffie-Hellman
const a = "77076d0a7318a57d3c16c17251b26645df4c2f87ebc0992ab177fba51db92c2a", A = "8520f0098930a754748b7ddcb43ef75a0dbf3a0d26381af4eba4a98eaa9b4e6a";
const b = "5dab087e624a8a4b79e17f8b83800ee66f3bb1292618b6fd1c2f8b27ff88e0eb", B = "de9edb7d7b7dc1b4d35b61c2ece435373f8343c85b78674dadfc7e146f882b4f";
const k = "4a5d9d5ba4ce2de1728e3bf480350f25e07e21c947d19e3376f09b3c1e161742";
expect( job( "x25519_public", fromHex( a ) ).out === A, "rfc7748 alice public" );
expect( job( "x25519_public", fromHex( b ) ).out === B, "rfc7748 bob public" );
expect( job( "x25519_shared", Buffer.concat( [ fromHex( a ), fromHex( B ) ] ) ).out === k, "rfc7748 shared a" );
expect( job( "x25519_shared", Buffer.concat( [ fromHex( b ), fromHex( A ) ] ) ).out === k, "rfc7748 shared b" );

// AES-GCM ( tag 128 bits, any IV size ) and AES-CBC with PKCS#7
const gcm = JSON.parse( fs.readFileSync( "build/wycheproof/aes_gcm_test.json" ) );
let gcmCount = 0;
for ( const group of gcm.testGroups ) for ( const t of group.tests ) {
  gcmCount++;
  const key = fromHex( t.key ), iv = fromHex( t.iv ), aad = fromHex( t.aad ), msg = fromHex( t.msg ), ct = fromHex( t.ct ), tag = fromHex( t.tag );
  const label = "aes-gcm tc" + t.tcId + " " + t.comment + " " + t.flags;
  if ( t.result === "valid" ) {
    const enc = job( "aes_gcm_encrypt", Buffer.concat( [ key, iv, aad, msg ] ), key.length, iv.length, aad.length, msg.length );
    expect( enc.out === hex( Buffer.concat( [ ct, tag ] ) ), label + " encrypt" );
    const dec = job( "aes_gcm_decrypt", Buffer.concat( [ key, iv, aad, ct, tag ] ), key.length, iv.length, aad.length, ct.length );
    expect( dec.out === t.msg, label + " decrypt" );
  } else {
    const dec = job( "aes_gcm_decrypt", Buffer.concat( [ key, iv, aad, ct, tag ] ), key.length, iv.length, aad.length, ct.length );
    expect( dec.status !== 0, label + " must not decrypt, status " + dec.status );
  }
}
console.log( "aes-gcm:", gcmCount, "vectors" );

const cbc = JSON.parse( fs.readFileSync( "build/wycheproof/aes_cbc_pkcs5_test.json" ) );
let cbcCount = 0;
for ( const group of cbc.testGroups ) for ( const t of group.tests ) {
  cbcCount++;
  const key = fromHex( t.key ), iv = fromHex( t.iv ), msg = fromHex( t.msg ), ct = fromHex( t.ct );
  const label = "aes-cbc tc" + t.tcId + " " + t.comment + " " + t.flags;
  const dec = job( "aes_cbc_decrypt", Buffer.concat( [ key, iv, ct ] ), key.length, ct.length );
  if ( t.result === "valid" ) {
    expect( dec.out === t.msg, label + " decrypt" );
    expect( job( "aes_cbc_encrypt", Buffer.concat( [ key, iv, msg ] ), key.length, msg.length ).out === t.ct, label + " encrypt" );
  } else expect( dec.status !== 0, label + " must not decrypt" );
}
console.log( "aes-cbc:", cbcCount, "vectors" );

console.log( ok, "ok,", bad, "bad" );
process.exit( bad ? 1 : 0 );
