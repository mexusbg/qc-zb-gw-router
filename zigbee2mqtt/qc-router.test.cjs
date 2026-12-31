"use strict";
const zhc = require("zigbee-herdsman-converters");
const assert = require("node:assert/strict");
const test = require("node:test");
const def = require("./qc-router.cjs");
const d = {ieeeAddr:"0x0011223344556677", modelID:"TYZS3-router", manufacturerName:"QC-ZB-GW", type:"Router"};
test("isolated match, readback, LED and power limits", async () => {
    zhc.addExternalDefinition(def);
    const match = await zhc.findByDevice(d);
    assert.equal(match.model, "QC-GW-01");
    for (const other of [{modelID:"other"}, {manufacturerName:"other"}, {type:"Coordinator"}]) {
        assert.notEqual((await zhc.findByDevice({...d, ...other}))?.model, "QC-GW-01");
    }
    const props = match.exposes.map(e=>e.property);
    assert.ok(props.includes("identify"));
    assert.equal(new Set(props).size,10);
    const power = match.exposes.find(e=>e.property==="transmit_power");
    assert.deepEqual([power.value_min,power.value_max,power.value_step],[0,19,1]);
    const tz = match.toZigbee.find(t=>t.key.includes("status_led"));
    const from = match.fromZigbee.find(f=>f.cluster === "genBasic");
    let writes = 0;
    const raw = {20736:59,20737:3,20738:0,20739:0,20740:10,20741:1,20742:-33,20743:11,20744:"7.5.2-r5"};
    const ep = {ID:1,deviceIeeeAddress:d.ieeeAddr, read:async()=>raw,write:async(c,p)=>{
        assert.equal(c,"genBasic"); const [id,v]=Object.entries(p)[0];
        assert.equal(v.type,Number(id)===20741?16:40); raw[id]=v.value; writes++;
    }};
    assert.equal(from.convert(null,{data:raw}).wifi_rssi,-33);
    assert.equal(from.convert(null,{data:{...raw,20742:-128}}).wifi_rssi,null);
    assert.equal(from.convert(null,{data:{modelId:d.modelID}}),undefined);
    assert.equal((await tz.convertSet(ep,"status_led","OFF")).state.status_led,"OFF");
    for(let i=0;i<=19;i++) assert.equal((await tz.convertSet(ep,"transmit_power",i)).state.transmit_power,i);
    for(const bad of [-1,20,255,3.5,"19","",null]) await assert.rejects(tz.convertSet(ep,"transmit_power",bad));
    await assert.rejects(tz.convertSet({...ep,write:async()=>{}},"transmit_power",18),/readback/);
    await assert.rejects(tz.convertSet({...ep,ID:2},"status_led","ON"));
    await assert.rejects(tz.convertSet(ep,"neighbors",0));
    assert.equal(writes,21);
});
