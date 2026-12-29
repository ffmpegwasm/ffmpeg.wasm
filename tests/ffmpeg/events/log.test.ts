import { expect } from "vitest";
import type { LogEvent } from "@ffmpeg/ffmpeg";
import { test } from "../../helpers/ffmpeg.js";

test("delivers log events while exec runs", async ({ ffmpeg }) => {
  const logs: LogEvent[] = [];
  const onLog = (e: LogEvent) => logs.push(e);
  ffmpeg.on("log", onLog);
  await ffmpeg.exec(["-version"]);
  ffmpeg.off("log", onLog);
  const banner = logs.find((l) => /ffmpeg version/.test(l.message));
  expect(banner).toEqual({ type: expect.any(String), message: expect.any(String) });
});

test("stops delivering after off()", async ({ ffmpeg }) => {
  const logs: LogEvent[] = [];
  const onLog = (e: LogEvent) => logs.push(e);
  ffmpeg.on("log", onLog);
  ffmpeg.off("log", onLog);
  await ffmpeg.exec(["-version"]);
  expect(logs).toEqual([]);
});

test("calls every listener", async ({ ffmpeg }) => {
  const first: LogEvent[] = [];
  const second: LogEvent[] = [];
  const onFirst = (e: LogEvent) => first.push(e);
  const onSecond = (e: LogEvent) => second.push(e);
  ffmpeg.on("log", onFirst);
  ffmpeg.on("log", onSecond);
  await ffmpeg.exec(["-version"]);
  ffmpeg.off("log", onFirst);
  ffmpeg.off("log", onSecond);
  expect(first.length).to.be.above(0);
  expect(second).toEqual(first);
});
