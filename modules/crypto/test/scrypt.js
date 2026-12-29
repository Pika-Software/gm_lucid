// scrypt: the RFC 7914 vectors and a differential test against node's crypto.scryptSync ( OpenSSL ).
const fs = require( "fs" );
const crypto = require( "crypto" );
const mod = new WebAssembly.Module( fs.readFileSync( "dist/crypto.wasm" ) );

function scrypt( password, salt, n, r, p, length ) {
  const x = new WebAssembly.Instance( mod ).exports;
  const input = Buffer.concat( [ Buffer.from( password ), Buffer.from( salt ) ] );
  const ptr = x.prepare( input.length );
  new Uint8Array( x.memory.buffer, ptr, input.length ).set( input );
  const status = x.scrypt( ptr, Buffer.from( password ).length, Buffer.from( salt ).length, n, r, p, length );
  return status === 0 ? Buffer.from( new Uint8Array( x.memory.buffer, x.output_ptr(), x.output_len() ) ).toString( "hex" ) : "status " + status;
}

let ok = 0, bad = 0;
function expect( cond, label ) { if ( cond ) ok++; else { bad++; console.log( "BAD", label ); } }

const rfc = [
  [ "", "", 16, 1, 1, 64, "77d6576238657b203b19ca42c18a0497f16b4844e3074ae8dfdffa3fede21442fcd0069ded0948f8326a753a0fc81f17e8d3e0fb2e0d3628cf35e20c38d18906" ],
  [ "password", "NaCl", 1024, 8, 16, 64, "fdbabe1c9d3472007856e7190d01e9fe7c6ad7cbc8237830e77376634b3731622eaf30d92e22a3886ff109279d9830dac727afb94a83ee6d8360cbdfa2cc0640" ],
  [ "pleaseletmein", "SodiumChloride", 16384, 8, 1, 64, "7023bdcb3afd7348461c06cd81fd38ebfda8fbba904f8e3ea9b543f6545da1f2d5432955613f0fcf62d49705242a9af9e61e85dc0d651e40dfcf017b45575887" ]
];
for ( const [ pwd, salt, n, r, p, len, want ] of rfc ) {
  const t0 = process.hrtime.bigint();
  const got = scrypt( pwd, salt, n, r, p, len );
  expect( got === want, `rfc7914 N=${ n } r=${ r } p=${ p } got ${ got }` );
  console.log( `rfc7914 N=${ n } r=${ r } p=${ p }: ${ Number( process.hrtime.bigint() - t0 ) / 1e6 } ms` );
}

let rnd = 12345;
const next = m => ( rnd = ( rnd * 1103515245 + 12345 ) & 0x7fffffff ) % m;
for ( let i = 0; i < 40; i++ ) {
  const n = 1 << ( 1 + next( 11 ) ), r = 1 + next( 6 ), p = 1 + next( 4 ), len = 1 + next( 100 );
  const pwd = crypto.randomBytes( next( 40 ) ), salt = crypto.randomBytes( next( 40 ) );
  const want = crypto.scryptSync( pwd, salt, len, { N: n, r, p, maxmem: 1 << 30 } ).toString( "hex" );
  expect( scrypt( pwd, salt, n, r, p, len ) === want, `random N=${ n } r=${ r } p=${ p } len=${ len }` );
}
console.log( ok, "ok,", bad, "bad" );
process.exit( bad ? 1 : 0 );
