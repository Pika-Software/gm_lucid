const fs = require( "fs" );
const src = fs.readFileSync( "build/argon2/src/test.c", "utf8" );
const start = src.indexOf( "version = ARGON2_VERSION_NUMBER" );
const body = src.slice( start );
const re = /hashtest\(version,\s*(\d+),\s*(\d+),\s*(\d+),\s*"([^"]*)",\s*"([^"]*)",\s*"([0-9a-f]{64})",[\s\S]*?Argon2_(id|i|d)\);/g;
const mod = new WebAssembly.Module( fs.readFileSync( process.argv[ 2 ] || "dist/crypto.wasm" ) );
const types = { d: 0, i: 1, id: 2 };
let ok = 0, bad = 0, skipped = 0, m;
const hex = b => Buffer.from( b ).toString( "hex" );
while ( ( m = re.exec( body ) ) ) {
  const [ , t, mlog, p, pwd, salt, ref, type ] = m;
  if ( +mlog >= 20 ) { skipped++; continue; }
  const inst = new WebAssembly.Instance( mod ).exports;
  const input = Buffer.concat( [ Buffer.from( pwd ), Buffer.from( salt ) ] );
  const ptr = inst.prepare( input.length );
  new Uint8Array( inst.memory.buffer, ptr, input.length ).set( input );
  const t0 = process.hrtime.bigint();
  const status = inst.argon2( ptr, types[ type ], +t, 1 << +mlog, +p, 32, pwd.length, salt.length, 0, 0 );
  const ms = Number( process.hrtime.bigint() - t0 ) / 1e6;
  const got = status === 0 ? hex( new Uint8Array( inst.memory.buffer, inst.output_ptr(), inst.output_len() ) ) : "status " + status;
  const pass = got === ref;
  pass ? ok++ : bad++;
  console.log( `${ pass ? "ok " : "BAD" } argon2${ type } t=${ t } m=2^${ mlog } p=${ p } ${ pwd }/${ salt } ${ ms.toFixed( 0 ) } ms${ pass ? "" : " got " + got + " want " + ref }` );
}
console.log( `${ ok } ok, ${ bad } bad, ${ skipped } skipped ( m >= 2^20 )` );
process.exit( bad || ok === 0 ? 1 : 0 );
