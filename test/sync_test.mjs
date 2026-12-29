/**
 * The companion page's connection code against a pretended Flipper, which reads
 * and writes the messages with the official definitions.
 *
 *     node test/sync_test.mjs <folder>
 *
 * The folder holds node_modules/protobufjs and, as proto/, a clone of
 * https://github.com/flipperdevices/flipperzero-protobuf
 */
import assert from "node:assert/strict";
import {createHash} from "node:crypto";
import {createRequire} from "node:module";
import {resolve} from "node:path";
import {concat, connectBluetooth, connectUsb, installTimetable} from "../web/flipper.js";

const folder = resolve(process.argv[2]);
const protobuf = createRequire(`${folder}/`)("protobufjs");
const root = new protobuf.Root();
root.resolvePath = (origin, target) => `${folder}/proto/${target.split("/").pop()}`;
root.loadSync("flipper.proto");
const Main = root.lookupType("PB.Main");
const Status = root.lookupEnum("PB.CommandStatus").values;

const FOLDER = "/ext/apps_data/lbj_receiver";
const md5 = (data) => createHash("md5").update(data).digest("hex");

/* The files, and the RPC as the firmware does it */
class Storage {
    constructor(options = {}) {
        this.options = options;
        this.files = new Map([[`${FOLDER}/timetable.bin`, Buffer.from("old")]]);
        this.folders = new Set(["/ext/apps_data"]);
        this.busy = options.busy ?? 0;
        this.input = Buffer.alloc(0);
        this.writing = null;
        this.commands = [];
    }

    /* Bytes in, answers out */
    receive(data) {
        const answers = [];
        this.input = Buffer.concat([this.input, data]);
        for(;;) {
            const reader = protobuf.Reader.create(this.input);
            let message;
            try {
                message = Main.decodeDelimited(reader);
            } catch(error) {
                if(error instanceof RangeError) break;
                throw error;
            }
            this.input = this.input.subarray(reader.pos);
            const answer = this.run(message);
            if(answer) {
                const main = {commandId: message.commandId, empty: {}, ...answer};
                if(answer.storageMd5sumResponse) delete main.empty;
                answers.push(Buffer.from(Main.encodeDelimited(main).finish()));
            }
            if(!this.input.length) break;
        }
        return Buffer.concat(answers);
    }

    run(message) {
        const status = (name) => ({commandStatus: Status[name]});
        this.commands.push(message.content);
        switch(message.content) {
        case "storageMkdirRequest": {
            const {path} = message.storageMkdirRequest;
            if(this.folders.has(path)) return status("ERROR_STORAGE_EXIST");
            this.folders.add(path);
            return status("OK");
        }
        case "storageWriteRequest": {
            const {path, file} = message.storageWriteRequest;
            assert(file.data.length <= 512);
            if(this.writing?.id !== message.commandId) {
                this.writing = {id: message.commandId, parts: [], failed: false};
            }
            if(this.writing.failed) return null;
            if(this.options.full) {
                this.writing.failed = true;
                return status("ERROR_STORAGE_INTERNAL");
            }
            this.writing.parts.push(Buffer.from(file.data));
            if(message.hasNext) return null;
            const data = Buffer.concat(this.writing.parts);
            if(this.options.damage) data[100] ^= 1;
            this.files.set(path, data);
            return status("OK");
        }
        case "storageMd5sumRequest": {
            const data = this.files.get(message.storageMd5sumRequest.path);
            if(!data) return status("ERROR_STORAGE_NOT_EXIST");
            return {storageMd5sumResponse: {md5sum: md5(data)}};
        }
        case "storageDeleteRequest":
            if(this.busy-- > 0) return status("ERROR_STORAGE_ALREADY_OPEN");
            this.files.delete(message.storageDeleteRequest.path);
            return status("OK");
        case "storageRenameRequest": {
            const {oldPath, newPath} = message.storageRenameRequest;
            if(this.files.has(newPath)) return status("ERROR_STORAGE_EXIST");
            this.files.set(newPath, this.files.get(oldPath));
            this.files.delete(oldPath);
            return status("OK");
        }
        default:
            assert.fail(`unexpected ${message.content}`);
        }
    }
}

/* Web Serial, with the console in front of the RPC */
function fakeSerial(storage) {
    let out;
    let typed = "";
    let rpc = false;
    let banner = "\r\n   Welcome to Flipper Zero\r\n >> not a prompt\r\n\r\n>: ";
    const send = (data) => {
        /* In uneven pieces */
        for(let at = 0; at < data.length; at += 7) out.enqueue(Uint8Array.from(data.subarray(at, at + 7)));
    };
    const port = {
        open: async () => {
            port.readable = new ReadableStream({
                start(controller) {
                    out = controller;
                    send(Buffer.from(banner));
                },
            });
            port.writable = new WritableStream({
                write(data) {
                    if(rpc) return send(storage.receive(Buffer.from(data)));
                    typed += Buffer.from(data).toString();
                    send(Buffer.from(data.map((c) => c)).subarray(0, data.length - 1));
                    assert.equal(typed, "start_rpc_session\r");
                    send(Buffer.from("\r\n"));
                    rpc = true;
                },
            });
        },
        close: async () => (port.closed = true),
    };
    return {port, requestPort: async () => port};
}

/* Web Bluetooth, with the firmware's flow control: a buffer that is announced as
 * empty again only when it was filled to the last byte */
function fakeBluetooth(storage) {
    const BUFFER = 1024;
    let budget = BUFFER;
    const make = (extra) => Object.assign(new EventTarget(), {startNotifications: async () => {}}, extra);
    const number = (value) => {
        const view = new DataView(new ArrayBuffer(4));
        view.setUint32(0, value);
        return view;
    };
    const notify = (characteristic, value) => {
        characteristic.value = value;
        characteristic.dispatchEvent(new Event("characteristicvaluechanged"));
    };
    let pairing = true;
    const flow = make({
        readValue: async () => number(budget),
        startNotifications: async () => {
            if(pairing) {
                pairing = false;
                throw new Error("GATT operation failed: not paired");
            }
        },
    });
    const from = make({});
    const to = make({
        writeValueWithResponse: async (data) => {
            assert(data.length <= 180);
            assert(data.length <= budget, "more than the buffer holds");
            budget -= data.length;
            const answer = storage.receive(Buffer.from(data));
            setTimeout(() => {
                if(budget === 0) {
                    budget = BUFFER;
                    notify(flow, number(budget));
                }
                if(answer.length) notify(from, new DataView(Uint8Array.from(answer).buffer));
            }, 0);
        },
    });
    const service = {
        getCharacteristic: async (uuid) =>
            ({"19ed82ae-ed21-4c9d-4145-228e61fe0000": from,
              "19ed82ae-ed21-4c9d-4145-228e62fe0000": to,
              "19ed82ae-ed21-4c9d-4145-228e63fe0000": flow})[uuid],
    };
    const device = new EventTarget();
    device.gatt = {
        connect: async () => device.gatt,
        getPrimaryService: async () => service,
        disconnect: () => (device.closed = true),
    };
    return {device, requestDevice: async () => device};
}

const table = new Uint8Array(113847).map((_, i) => (i * 7919) >> 5);
const sum = md5(table);
const links = {
    usb: (storage) => connectUsb(fakeSerial(storage)),
    bluetooth: (storage) => connectBluetooth(fakeBluetooth(storage)),
};

for(const [name, connect] of Object.entries(links)) {
    /* As it should be, with the old table in use at first */
    let storage = new Storage({busy: 2});
    let flipper = await connect(storage);
    let last = 0;
    await installTimetable(flipper, table, sum, (part) => {
        assert(part > last);
        last = part;
    });
    assert.equal(last, 1);
    assert.equal(md5(storage.files.get(`${FOLDER}/timetable.bin`)), sum);
    assert(!storage.files.has(`${FOLDER}/timetable.new`));
    await flipper.close();

    /* Whatever goes wrong before the new one has arrived leaves the old one */
    for(const [options, message] of [
        [{damage: true}, /damaged/],
        [{full: true}, /Cannot write .*storage error/],
        [{busy: 99}, /in use/],
    ]) {
        storage = new Storage(options);
        flipper = await connect(storage);
        await assert.rejects(installTimetable(flipper, table, sum), message);
        assert.equal(storage.files.get(`${FOLDER}/timetable.bin`).toString(), "old");
        await flipper.close();
    }
    console.log(`${name}: ok`);
}

/* Unplugged in the middle */
{
    const serial = fakeSerial(new Storage());
    const flipper = await connectUsb(serial);
    flipper.link.write = async () => {};
    const work = installTimetable(flipper, table, sum);
    flipper.link.onclose();
    await assert.rejects(work, /was lost/);
    console.log("unplugged: ok");
}
assert.equal(concat(Uint8Array.of(1), Uint8Array.of(2, 3)).length, 3);
process.exit(0);
