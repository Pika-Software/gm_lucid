// The HTTP/2 server of tests/https.py. Usage: node tests/http2.mjs <certificate> <key>, prints its port
import { createSecureServer } from "node:http2";
import { readFileSync } from "node:fs";

let sessions = 0;
const [cert, key] = process.argv.slice(2).map((name) => readFileSync(name));
const server = createSecureServer({ cert, key, allowHTTP1: true, maxSessionMemory: 100 }, async (request, response) => {
    const url = new URL(request.url, "https://x");
    const parts = [];
    for await (const part of request) parts.push(part);
    const body = Buffer.concat(parts);
    if (url.pathname === "/large") return response.end(Buffer.alloc(Number(url.searchParams.get("size")), "x"));
    // long enough that all requests of a test are open at the same time
    if (url.pathname === "/wait") await new Promise((done) => setTimeout(done, 200));
    response.end(`HTTP/${request.httpVersion} ${request.method} ${body.length} bytes, ${sessions} sessions`);
});
server.on("session", () => sessions++);
server.listen(0, "127.0.0.1", () => console.log(server.address().port));
