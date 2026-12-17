# core/rt: third-party material

The runtime core is our own code (MIT, the repository LICENSE). Its kernel, loader and IPC were rewritten from the
ports' runtimes, which carry this lineage; no file is copied.

| What | Reference | Licence |
|---|---|---|
| kernel, loader, IPC message layout | the ports' runtimes: LAS Recomp (Peiikai), Power Moon Recomp, port A | MIT |
| svcBreak kind + failed Result line; guest call chain of the first invalid-handle waits (idea) | shkankin/EoWRecomp c45ae525df (Peiikai / EoWRecomp contributors) | MIT |
| TIPC message layout | SuperMarioWonderRecomp `runtime/src/ipc.cpp` (BelmanteGu), as credited in the ports' ipc.c | MIT |
| kernel sync rules of 12-01: oldest waiter first among equal priorities, waiters bit kept on a kernel take, condvar key reset after a timeout, compare-and-swap arbiter updates | ideas from EoWRecomp (github.com/shkankin/EoWRecomp, Peiikai / EoWRecomp contributors) commits 576d1300da, 72b38ff9ea, 3f8abb4a0f, 99ea82c550; re-implemented from the description, no code copied | MIT |
