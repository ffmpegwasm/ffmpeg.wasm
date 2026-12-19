---- MODULE FFmpegWorker ----
EXTENDS Naturals, Sequences, FiniteSets

\* Models the concurrent TypeScript client/worker protocol in
\* packages/ffmpeg/src/classes.ts and packages/ffmpeg/src/worker.ts.
\* Verifies: strict worker serialization, no double-settlement,
\* clean termination/crash draining, and eventual settlement.

CONSTANTS ReqIds, MaxQueue

VARIABLES
  loaded,         \* BOOLEAN: whether core wasm is loaded in worker
  terminated,     \* BOOLEAN: whether worker has been terminated or crashed
  reqState,       \* [ReqIds -> {"unused", "pending", "running", "resolved", "rejected"}]
  queue,          \* Seq(ReqIds): serialized self.onmessage promise queue
  runningCount,   \* Nat: number of wasm calls executing concurrently
  settleCount     \* [ReqIds -> Nat]: how many times each promise settled

vars == <<loaded, terminated, reqState, queue, runningCount, settleCount>>

Init ==
  /\ loaded = FALSE
  /\ terminated = FALSE
  /\ reqState = [r \in ReqIds |-> "unused"]
  /\ queue = <<>>
  /\ runningCount = 0
  /\ settleCount = [r \in ReqIds |-> 0]

\* Caller enqueues a new RPC (load / exec / writeFile / readFile)
Issue(r) ==
  /\ ~terminated
  /\ reqState[r] = "unused"
  /\ Len(queue) < MaxQueue
  /\ reqState' = [reqState EXCEPT ![r] = "pending"]
  /\ queue' = Append(queue, r)
  /\ UNCHANGED <<loaded, terminated, runningCount, settleCount>>

\* Worker dequeues head of serialized queue and starts executing
StartNext ==
  /\ ~terminated
  /\ runningCount = 0
  /\ Len(queue) > 0
  /\ LET r == Head(queue) IN
     /\ reqState[r] = "pending"
     /\ reqState' = [reqState EXCEPT ![r] = "running"]
     /\ queue' = Tail(queue)
     /\ runningCount' = 1
     /\ UNCHANGED <<loaded, terminated, settleCount>>

\* Worker finishes active RPC normally (may also mark loaded)
FinishOk(r) ==
  /\ ~terminated
  /\ reqState[r] = "running"
  /\ reqState' = [reqState EXCEPT ![r] = "resolved"]
  /\ runningCount' = 0
  /\ settleCount' = [settleCount EXCEPT ![r] = @ + 1]
  /\ loaded' = TRUE
  /\ UNCHANGED <<terminated, queue>>

\* Worker finishes active RPC with an error (e.g. exit code / FS error)
FinishErr(r) ==
  /\ ~terminated
  /\ reqState[r] = "running"
  /\ reqState' = [reqState EXCEPT ![r] = "rejected"]
  /\ runningCount' = 0
  /\ settleCount' = [settleCount EXCEPT ![r] = @ + 1]
  /\ UNCHANGED <<loaded, terminated, queue>>

\* Caller aborts a pending or running RPC via AbortSignal
Abort(r) ==
  /\ reqState[r] \in {"pending", "running"}
  /\ reqState' = [reqState EXCEPT ![r] = "rejected"]
  /\ settleCount' = [settleCount EXCEPT ![r] = @ + 1]
  /\ IF reqState[r] = "running"
       THEN runningCount' = 0 /\ queue' = queue
       ELSE runningCount' = runningCount /\ queue' = SelectSeq(queue, LAMBDA x: x # r)
  /\ UNCHANGED <<loaded, terminated>>

\* Caller calls terminate() or worker crashes: fail() snapshots & rejects all pending/running
TerminateOrCrash ==
  /\ ~terminated
  /\ terminated' = TRUE
  /\ loaded' = FALSE
  /\ runningCount' = 0
  /\ queue' = <<>>
  /\ settleCount' = [r \in ReqIds |->
       IF reqState[r] \in {"pending", "running"} THEN settleCount[r] + 1 ELSE settleCount[r]]
  /\ reqState' = [r \in ReqIds |->
       IF reqState[r] \in {"pending", "running"} THEN "rejected" ELSE reqState[r]]

\* Terminal state stutter so TLC treats post-termination as intentional rather than deadlock
Terminated ==
  /\ terminated
  /\ UNCHANGED vars

Next ==
  \/ \E r \in ReqIds: Issue(r) \/ FinishOk(r) \/ FinishErr(r) \/ Abort(r)
  \/ StartNext
  \/ TerminateOrCrash
  \/ Terminated

Fairness ==
  /\ WF_vars(StartNext)
  /\ \A r \in ReqIds: WF_vars(FinishOk(r) \/ FinishErr(r) \/ Abort(r))

Spec == Init /\ [][Next]_vars /\ Fairness

\* ===== Safety Invariants =====
TypeOK ==
  /\ loaded \in BOOLEAN
  /\ terminated \in BOOLEAN
  /\ reqState \in [ReqIds -> {"unused", "pending", "running", "resolved", "rejected"}]
  /\ runningCount \in {0, 1}
  /\ settleCount \in [ReqIds -> 0..1]

MutualExclusion == runningCount <= 1

NoDoubleSettle == \A r \in ReqIds: settleCount[r] <= 1

PostTerminateClean ==
  terminated =>
    /\ runningCount = 0
    /\ Len(queue) = 0
    /\ \A r \in ReqIds: reqState[r] \notin {"pending", "running"}

\* ===== Liveness Property =====
EventualSettlement ==
  \A r \in ReqIds:
    (reqState[r] \in {"pending", "running"}) ~> (reqState[r] \in {"resolved", "rejected"})

====
