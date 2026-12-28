import {readFile} from "node:fs/promises";
import {pathToFileURL} from "node:url";
import {webcrypto} from "node:crypto";

globalThis.crypto ||= webcrypto;
const [site, resultType] = process.argv.slice(2);
const {createGraphC} = await import(pathToFileURL(site + "/graphc.mjs"));
const manifest = JSON.parse(await readFile(site + "/manifest.json", "utf8"));
const execute = await createGraphC(await readFile(site + "/app.wasm"), manifest);
let input = "";
for await (const chunk of process.stdin) input += chunk;
for (const [index, test] of JSON.parse(input).entries()) {
    const args = test.args.map((value, i) =>
        manifest.signature.interface.params[i] === "i64" ? BigInt(value) : value);
    const {result} = execute(args);
    const actual = resultType === "i64" ? String(result) : result;
    const matches = resultType === "array"
        ? Array.isArray(actual) && actual.length === test.expected.length
          && actual.every((value, i) => value === test.expected[i])
        : actual === test.expected;
    if (!matches)
        throw new Error("WebAssembly test " + (index + 1) + " expected " + test.expected + ", got " + actual);
}
