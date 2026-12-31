"use strict";

const {Binary, Numeric, Text, access} = require("zigbee-herdsman-converters");
const {identify, poll} = require("zigbee-herdsman-converters/lib/modernExtend");
const cluster = "genBasic";
const maxPower = 19;
const fields = ["uptime_seconds", "neighbors", "children", "watchdog_warnings",
    "transmit_power", "status_led", "wifi_rssi", "zigbee_channel", "firmware_version"];
const attrs = fields.map((_, i) => 0x5100 + i);
const address = /^0x[0-9a-f]{16}$/i;

function decode(data) {
    if (!attrs.every((id) => Object.hasOwn(data, id))) return;
    const state = Object.fromEntries(fields.map((key, i) => [key, data[attrs[i]]]));
    if (![true, false, 0, 1].includes(state.status_led)) return;
    state.status_led = state.status_led ? "ON" : "OFF";
    // Invalidate an expired or missing UART sample, never publish -128 dBm.
    if (!(state.wifi_rssi < 0 && state.wifi_rssi >= -127)) state.wifi_rssi = null;
    return state;
}
async function snapshot(ep) {
    if (ep.ID !== 1 || !address.test(ep.deviceIeeeAddress)) throw new Error("Wrong router endpoint");
    const result = decode(await ep.read(cluster, attrs));
    if (!result) throw new Error("Missing router telemetry");
    return result;
}
const numeric = (name, label, description, unit) => {
    const n = new Numeric(name, access.STATE_GET).withLabel(label).withDescription(description).withCategory("diagnostic");
    return unit ? n.withUnit(unit) : n;
};
const diagnostics = {
    isModernExtend: true,
    exposes: [
        new Binary("status_led", access.ALL, "ON", "OFF").withLabel("Status LEDs").withCategory("config")
            .withDescription("Wi-Fi and Zigbee indicators. Identify, startup and update flashes remain enabled."),
        new Numeric("transmit_power", access.ALL).withUnit("dBm").withValueMin(0).withValueMax(maxPower).withValueStep(1)
            .withLabel("Zigbee transmit power").withCategory("config")
            .withDescription("Router only. Default 10 dBm. Up to 19 dBm on r5. Use the lowest reliable level within local limits."),
        numeric("neighbors","Zigbee neighbors","Entries in the radio neighbor table. Routes may change."),
        numeric("children","Direct children","End devices attached directly to this router. Entries may age out slowly."),
        numeric("wifi_rssi","Wi-Fi signal","Signal at the WRG1 bridge. Independent of Zigbee link quality.","dBm"),
        numeric("zigbee_channel","Zigbee channel","Current channel of the joined network."),
        numeric("uptime_seconds","Radio uptime","Time since the Zigbee radio started.","s"),
        numeric("watchdog_warnings","Watchdog warnings","Radio watchdog warnings since startup."),
        new Text("firmware_version", access.STATE_GET).withLabel("Radio firmware").withCategory("diagnostic")
            .withDescription("Running TYZS3 build, read from the radio."),
    ],
    fromZigbee: [{cluster, type: ["attributeReport", "readResponse"], convert: (_model, msg) => decode(msg.data)}],
    toZigbee: [{
        key: fields,
        convertGet: async (ep) => { await snapshot(ep); },
        convertSet: async (ep, key, value) => {
            let payload;
            if (key === "status_led" && ["ON","OFF"].includes(value)) {
                payload = {0x5105: {type: 0x10, value: Number(value === "ON")}};
            } else if (key === "transmit_power" && Number.isInteger(value) && value >= 0 && value <= maxPower) {
                payload = {0x5104: {type: 0x28, value}};
            } else throw new Error("Expected status_led ON/OFF or integer power 0.." + maxPower + " dBm");
            if (ep.ID !== 1 || !address.test(ep.deviceIeeeAddress)) throw new Error("Wrong router endpoint");
            await ep.write(cluster, payload);
            const state = await snapshot(ep);
            if (state[key] !== value) throw new Error("Requested setting differs from radio readback: " + state[key]);
            return {state};
        },
    }],
    configure: [async (device) => { await snapshot(device.getEndpoint(1)); }],
};
module.exports = {
    fingerprint: [{type: "Router", manufacturerName: "QC-ZB-GW", modelID: "TYZS3-router"}],
    model: "QC-GW-01", vendor: "Tuya", description: "Zigbee router with Wi-Fi diagnostics",
    extend: [identify(), diagnostics, poll({key: "qc_router", defaultIntervalSeconds: 60,
        poll: (device) => snapshot(device.getEndpoint(1))})],
};
