import { expect } from "vitest";
import { test } from "../../helpers/core.js";

test("sets ret and timeout back to -1", async ({ core }) => {
  core.ret = 1024;
  core.timeout = 1024;
  core.reset();
  expect(core.ret).to.equal(-1);
  expect(core.timeout).to.equal(-1);
});

test("keeps the logger and progress handlers", async ({ core }) => {
  const logger = () => {};
  const progress = () => {};
  core.setLogger(logger);
  core.setProgress(progress);
  core.reset();
  const internal = core as unknown as { logger: unknown; progress: unknown };
  expect(internal.logger).to.equal(logger);
  expect(internal.progress).to.equal(progress);
});
