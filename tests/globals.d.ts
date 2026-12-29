import type { FFmpeg } from "@ffmpeg/ffmpeg";
import type { FuzzCall } from "./fuzz/lib.ts";

export interface FuzzCallResult {
  method?: string;
  ok?: unknown;
  error?: string;
}

declare global {
  namespace WebAssembly {
    const Suspending: unknown;
  }

  interface Window {
    FFmpegWASM: { FFmpeg: typeof FFmpeg };
    FFmpegUtil?: { fetchFile?: unknown };
    imported?: number;
    ready: boolean;
    reload: () => Promise<void>;
    runCase: (calls: FuzzCall[], timeout: number) => Promise<FuzzCallResult[]>;
    alive: () => Promise<boolean>;
    readBytes: (path: string) => Promise<number[]>;
  }
}
