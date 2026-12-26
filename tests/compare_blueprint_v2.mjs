// Run from a Qt development shell. Each measurement gets a fresh Qt process.
// Usage: node compare_blueprint_v2.mjs OLD_EXE NEW_EXE RESULTS.jsonl [rounds]
import assert from "node:assert/strict";
import { spawnSync } from "node:child_process";
import { appendFileSync, writeFileSync } from "node:fs";
import { resolve } from "node:path";

const [, , oldPath, newPath, output, roundsArg = "3"] = process.argv;
const rounds = Number(roundsArg);
assert(oldPath && newPath && output && Number.isSafeInteger(rounds) && rounds > 0,
  "Provide both benchmark executables, a new output path, and optionally a positive round count");
const paths = { before: resolve(oldPath), after: resolve(newPath) };
const env = { ...process.env, QT_QPA_PLATFORM: "offscreen" };
delete env.BLUEPRINT_AI_API_KEY;
const fingerprints = new Map();
const counts = new Map();
const write = row => appendFileSync(output, JSON.stringify(row) + "\n");
writeFileSync(output, "", { flag: "wx" });

for (let round = 1; round <= rounds; round++) {
  for (const nodes of [100, 500, 1000]) {
    for (const layout of ["dense", "crossing"]) {
      const key = nodes + "-" + layout;
      // Alternate direction to balance warm caches and power management.
      const order = (round + Number(layout === "dense")) % 2 ? ["after", "before"] : ["before", "after"];
      for (const version of order) {
        const run = spawnSync(paths[version], [String(nodes), layout], {
          encoding: "utf8", windowsHide: true, timeout: 180_000, env,
        });
        if (run.error) throw run.error;
        if (run.status !== 0 && run.stderr.includes("Reader timed out")) {
          write({ version, round, nodes, layout, timeout: run.stderr.split(":")[0].trim() });
          console.warn(round, version, key, "Reader timeout");
          continue;
        }
        assert.equal(run.status, 0, run.stderr);
        const data = JSON.parse(run.stdout);
        assert.equal(data.nodes, nodes);
        assert.equal(data.edges, 2 * nodes - 3);
        assert.equal(data.layout, layout);
        assert(data.openRouteMs > 0 && data.dragMs > 0 && data.deletePreviewMs > 0);
        const wires = [data.initialWires, data.movedWires, data.draggedWires];
        assert.equal(new Set(wires).size, 3, "The moves must change wire geometry");
        for (const digest of wires) assert.match(digest, /^[a-f0-9]{64}$/);
        const identity = [data.inputBytes, data.deleteCount, data.qt, data.platform, ...wires];
        if (fingerprints.has(key)) assert.deepEqual(identity, fingerprints.get(key), "Unexpected geometry or input change");
        fingerprints.set(key, identity);
        counts.set(version + key, (counts.get(version + key) ?? 0) + 1);
        write({ version, round, ...data });
        console.log(round, version, key, "scene", data.sceneOpenMs.toFixed(1), "ms");
      }
    }
  }
}
if (counts.size !== 12 || [...counts.values()].some(n => n < rounds)) {
  console.warn("Incomplete measurements. Report timeouts separately from completed samples.");
  process.exitCode = 1;
}
