// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
const assert = require('node:assert/strict');
const {execFileSync} = require('node:child_process');
const fs = require('node:fs');
const path = require('node:path');
const vm = require('node:vm');

const files = [
  'config-sil-flow.json',
  'config-sil-dc-flow.json',
  'config-sil-dc-bpt-flow.json',
  'config-sil-two-evse-flow.json',
  'config-sil-energy-management-flow.json',
  '../../applications/utils/docker/everest-docker-image/nodered/flows/config-sil-two-evse-flow.json',
];

const profiles = [];

function checkFlow(file) {
  const flow = JSON.parse(fs.readFileSync(path.join(__dirname, file)));
  const ids = new Set(flow.map((node) => node.id));
  assert.equal(ids.size, flow.length, 'duplicate node ids');
  for (const node of flow) {
    for (const wire of (node.wires || []).flat()) {
      assert(ids.has(wire), `missing wire target ${wire}`);
    }
  }
  const selectors = flow.filter((node) => node.type === 'ui_dropdown' && node.topic === 'car_profile');
  const triggers = flow.filter((node) => node.type === 'ui_button' && node.topic?.endsWith('/m2e/reset_car'));
  const expectedCars = /two-evse|energy-management/.test(file) ? 2 : 1;
  assert.equal(selectors.length, expectedCars, 'missing car picker');
  assert.equal(selectors.length, triggers.length, 'every plug button needs its own picker');
  assert(!flow.some((node) => node.topic === 'session_mode'));
  const instances = new Set();
  for (const trigger of triggers) {
    const base = trigger.topic.slice(0, -'/m2e/reset_car'.length);
    const instance = base.split('/').pop();
    assert(!instances.has(instance), `duplicate plug button for ${instance}`);
    instances.add(instance);
    const config = flow.find((node) => trigger.wires.flat().includes(node.id) && node.type === 'function');
    const wired = (node) => node.wires?.flat().includes(config.id);
    const pickers = selectors.filter(wired);
    assert.equal(pickers.length, 1);
    const picker = pickers[0];
    const initial = flow.find((node) => node.type === 'inject' && node.wires.flat().includes(picker.id));
    assert.equal(initial.payload, '{}');
    assert.equal(initial.topic, picker.topic);
    assert.equal(initial.payloadType, 'str');
    assert(picker.passthru && initial.once);
    const ackTopic = `${base}/e2m/command_ack`;
    assert(flow.some((node) => node.topic === ackTopic && wired(node)));
    assert.equal(config.outputs, 2);
    assert(flow.some((node) => node.type === 'ui_toast' && config.wires[1].includes(node.id)));
    assert(flow.some((node) => node.type === 'mqtt out' && config.wires[0].includes(node.id)));
    assert.equal(picker.options[0].label, 'Default car');
    assert.equal(picker.options[0].value, '{}');
    assert(picker.options.length > 1);
    function simulate(option, failureStage, failure) {
      const values = new Map();
      let now = 100;
      let timer;
      let sent;
      const sandbox = {
        Date: {now: () => now},
        context: {get: (key) => values.get(key), set: (key, value) => values.set(key, value)},
        node: {warn: () => {}, send: (value) => { sent = value; }},
        setTimeout: (fn) => { timer = fn; return 1; }, clearTimeout: () => { timer = null; },
      };
      const invoke = (msg) => vm.runInNewContext(`(function(msg) {${config.func}\n})(msg)`, {...sandbox, msg});
      const ack = (command, status) => invoke({topic: ackTopic, payload: {command, status}});
      if (option) assert.equal(invoke({topic: picker.topic, payload: option.value}), null);
      let output = invoke({topic: trigger.topic});
      for (const command of ['reset_car', 'patch_car']) {
        assert.equal(output[0].topic, `${base}/m2e/${command}`);
        assert.deepEqual(JSON.parse(output[0].payload),
          JSON.parse(command === 'patch_car' && option ? option.value : '{}'));
        assert.equal(invoke({topic: trigger.topic}), null);
        assert.equal(ack('query_state', 'Accepted'), null);
        assert.equal(invoke({topic: picker.topic, payload: picker.options[1].value}), null);
        if (command === failureStage) {
          if (failure === 'timeout') {
            timer();
            output = sent;
          } else {
            if (failure === 'late') now += 10001;
            output = ack(command, failure === 'late' ? 'Accepted' : 'Rejected');
          }
          assert.equal(output[0], null);
          assert.match(output[1].payload, failure === 'rejected' ? /rejected/i : /timed out/i);
          assert.equal(ack(command, 'Accepted'), null);
          return;
        }
        output = ack(command, 'Accepted');
      }
      assert.equal(output[0].topic, `everest_api/1/ev_driver_sim/${instance}_driver/m2e/plug`);
      assert.deepEqual(JSON.parse(output[0].payload), {});
      assert.equal(ack('patch_car', 'Accepted'), null);
    }
    for (const option of picker.options) {
      profiles.push([`${file} ${instance} ${option.label}`, JSON.parse(option.value)]);
    }
    simulate();
    const options = picker.options.slice(1);
    const ac = options.some((option) => option.label.startsWith('AC'));
    const basicOnly = instance === 'ev_manager_2' && expectedCars === 2;
    if (basicOnly) {
      for (const option of options) {
        assert.deepEqual(JSON.parse(option.value).protocols, ['IEC61851'], 'connector 2 supports basic AC only');
      }
    }
    const required = basicOnly || ac
      ? ['AC 3ph 16A', 'AC 1ph 32A']
      : ['DC ISO15118-2', 'DC ISO15118-20', 'DC ISO15118-20 BPT', 'DC ISO15118-20 MCS'];
    if (ac && !basicOnly) required.push('AC ISO15118-20', 'AC ISO15118-20 BPT');
    for (const label of required) assert(options.some((option) => option.label === label), `missing ${label}`);
    for (const option of options) {
      const patch = JSON.parse(option.value);
      const label = option.label;
      const protocol = label.includes('ISO15118-20') ? 'ISO15118_20' : label.includes('ISO15118-2') ? 'ISO15118_2' : 'IEC61851';
      const service = label.includes('MCS') ? 'MCS' : label.split(' ')[0];
      assert.deepEqual(patch.protocols, [protocol]);
      assert.deepEqual(patch.services, [service + (label.includes('BPT') ? '_BPT' : '')]);
      assert.deepEqual(patch.payment, [label.includes('Plug&Charge') ? 'Contract' : 'EIM']);
      if (service === 'AC') {
        assert.equal(patch.ac.phases, label.includes('1ph') ? 1 : 3);
        assert.equal(patch.ac.charging_current_a, label.includes('32A') ? 32 : 16);
      }
      if (label === 'AC 1ph 32A') assert.equal(patch.ac.max_charge_power_w, 22080);
      if (service === 'MCS') assert.equal(patch.inlet, 'MCS');
      if (label.includes('BPT')) assert.equal(patch.battery.discharge_min_soc_pct, 20);
      assert(!('mode' in patch || 'params' in patch));
      simulate(option);
    }
    for (const command of ['reset_car', 'patch_car']) {
      for (const failure of ['timeout', 'late', 'rejected']) simulate(undefined, command, failure);
    }
  }
}

for (const file of files) {
  try {
    checkFlow(file);
  } catch (error) {
    console.error(`${file}: ${error.message}`);
    process.exitCode = 1;
  }
}

execFileSync('python3', [path.join(__dirname, 'check-car-profiles.py')], {
  input: JSON.stringify(profiles),
  stdio: ['pipe', 'inherit', 'inherit'],
});
if (!process.exitCode) console.log(`${files.length} flows and ${profiles.length} picker options passed`);
