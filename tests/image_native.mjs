// Lets the tests of modules/image run against the native code: it takes the place of the WebAssembly module.
// Usage in modules/image: IMAGE_TEST=<image_test> node --import ../../tests/image_native.mjs --test "tests/*.test.js"
import { spawn, execFileSync } from "node:child_process";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";

// the test runner itself also loads this
if (process.env.IMAGE_TEST && process.argv[1]?.includes("test")) {
    // the calls are synchronous, so are named pipes
    const folder = fs.mkdtempSync(path.join(os.tmpdir(), "lucid-image-"));
    const [to, from] = [path.join(folder, "to"), path.join(folder, "from")];
    execFileSync("mkfifo", [to, from]);
    const child = spawn("sh", ["-c", 'exec "$0" --serve <"$1" >"$2"', process.env.IMAGE_TEST, to, from], { stdio: ["ignore", "ignore", "inherit"] });
    child.unref();
    const input = fs.openSync(to, "w");
    const output = fs.openSync(from, "r");
    fs.rmSync(folder, { recursive: true });

    const read = (size) => {
        const data = Buffer.alloc(size);
        for (let done = 0; done < size;) {
            const got = fs.readSync(output, data, done, size - done);
            if (got === 0) throw new Error("image_test ended");
            done += got;
        }
        return data;
    };
    const send = (data) => {
        for (let done = 0; done < data.length;) done += fs.writeSync(input, data, done);
    };

    const memory = { buffer: new ArrayBuffer(0) };
    let size = 0;
    const exports = {
        memory,
        tc_alloc(length) {
            memory.buffer = new ArrayBuffer(length);
            return 0;
        },
        tc_free() {},
        tc_convert(data, length, options, options_length) {
            const head = Buffer.alloc(8);
            head.writeUInt32LE(length, 0);
            head.writeUInt32LE(options_length, 4);
            send(Buffer.concat([head, Buffer.from(memory.buffer)]));
            const answer = read(8);
            size = answer.readUInt32LE(4);
            const result = read(size);
            memory.buffer = result.buffer.slice(result.byteOffset, result.byteOffset + size);
            return answer.readUInt32LE(0);
        },
        tc_output_ptr: () => 0,
        tc_output_len: () => size,
        tc_output_free() {},
    };
    WebAssembly.instantiate = async () => ({ instance: { exports } });
}
