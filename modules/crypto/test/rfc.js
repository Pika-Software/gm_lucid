const fs = require( "fs" );
const mod = new WebAssembly.Module( fs.readFileSync( "dist/crypto.wasm" ) );
const want = { 0: "512b391b6f1162975371d30919734294f868e3be3984f3c1a13a4db9fabe4acb", 1: "c814d9d1dc7f37aa13f0d77f2494bda1c8de6b016dd388d29952a4c4672b6ce8", 2: "0d640df58d78766c08c037a34a8b53c9d01ef0452d75b65eb52520e96b01e659" };
const pwd = Buffer.alloc( 32, 1 ), salt = Buffer.alloc( 16, 2 ), secret = Buffer.alloc( 8, 3 ), ad = Buffer.alloc( 12, 4 );
const input = Buffer.concat( [ pwd, salt, secret, ad ] );
let bad = 0;
for ( const type of [ 0, 1, 2 ] ) {
  const x = new WebAssembly.Instance( mod ).exports;
  const ptr = x.prepare( input.length );
  new Uint8Array( x.memory.buffer, ptr, input.length ).set( input );
  const st = x.argon2( ptr, type, 3, 32, 4, 32, 32, 16, 8, 12 );
  const got = Buffer.from( new Uint8Array( x.memory.buffer, x.output_ptr(), x.output_len() ) ).toString( "hex" );
  if ( st !== 0 || got !== want[ type ] ) bad++;
  console.log( [ "argon2d", "argon2i", "argon2id" ][ type ], st, got === want[ type ] ? "ok" : "BAD " + got );
}
process.exit( bad ? 1 : 0 );
