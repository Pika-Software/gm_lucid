// Lets the tests of modules/crypto run against the native code: it takes the place of the WebAssembly module.
// Usage in modules/crypto: CRYPTO_TEST=<crypto_test> node --require ../../tests/crypto_native.cjs test/rsa.js
const { spawn, execFileSync } = require( "node:child_process" );
const fs = require( "node:fs" );
const os = require( "node:os" );
const path = require( "node:path" );

// the tests are synchronous, so are named pipes
const folder = fs.mkdtempSync( path.join( os.tmpdir(), "lucid-crypto-" ) );
const [ to, from ] = [ path.join( folder, "to" ), path.join( folder, "from" ) ];
execFileSync( "mkfifo", [ to, from ] );
const child = spawn( "sh", [ "-c", 'exec "$0" --serve <"$1" >"$2"', process.env.CRYPTO_TEST, to, from ], { stdio: [ "ignore", "ignore", "inherit" ] } );
child.unref();
const input = fs.openSync( to, "w" );
const output = fs.openSync( from, "r" );
fs.rmSync( folder, { recursive: true } );

function read( size ) {
    const data = Buffer.alloc( size );
    for ( let done = 0; done < size; ) {
        const got = fs.readSync( output, data, done, size - done );
        if ( got === 0 ) throw new Error( "crypto_test ended" );
        done += got;
    }
    return data;
}

function send( data ) {
    for ( let done = 0; done < data.length; ) done += fs.writeSync( input, data, done );
}

const names = "argon2 scrypt aes_gcm_encrypt aes_gcm_decrypt aes_cbc_encrypt aes_cbc_decrypt x25519_public x25519_shared ed25519_public ed25519_sign ed25519_verify rsa_pkcs1_sign rsa_pkcs1_verify rsa_pss_sign rsa_pss_verify rsa_oaep_encrypt rsa_oaep_decrypt rsa_keygen".split( " " );

WebAssembly.Module = class {};
WebAssembly.Instance = class {
    constructor() {
        const memory = { buffer: new ArrayBuffer( 0 ) };
        let size = 0;
        this.exports = {
            memory,
            prepare( length ) {
                memory.buffer = new ArrayBuffer( length );
                return 0;
            },
            output_ptr: () => 0,
            output_len: () => size,
        };
        for ( const name of names ) {
            this.exports[ name ] = ( pointer, ...values ) => {
                const data = Buffer.from( memory.buffer );
                send( Buffer.concat( [ Buffer.from( [ name, data.length, values.length, ...values.map( value => value >>> 0 ) ].join( " " ) + "\n" ), data ] ) );
                const head = read( 8 );
                size = head.readUInt32LE( 4 );
                const result = read( size );
                memory.buffer = result.buffer.slice( result.byteOffset, result.byteOffset + size );
                return head.readInt32LE( 0 );
            };
        }
    }
};

const readFile = fs.readFileSync;
fs.readFileSync = ( file, ...rest ) => String( file ).endsWith( ".wasm" ) ? Buffer.alloc( 0 ) : readFile( file, ...rest );
