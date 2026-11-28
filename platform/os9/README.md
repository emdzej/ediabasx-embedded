# platform/os9

OS-9000/MIPS backend: ediabasx on the BMW MK4 navigation computer,
running NavX. It builds with the NavX SDK's `navx-cc` (clang, MIPS I,
soft float, position-independent OS-9 modules).

## What's here

- **`loaders.c`**: the SGBD and table loaders over OS-9 files. RBF names
  are case-insensitive, so there's no directory scan as in the POSIX
  loaders. The `_fn` pointers exist because the SDK's code can't take a
  function's address itself.
- **`serial.c`**: DS2 over a raw K-line (a pass-through cable, the echo
  read back and checked), at 9600 8E1. `--port /t1` on the unit takes t1
  from navxd with its line claim (navx-firmware `navxd/line.h`) and gives
  it back on disconnect; any other port is opened as it is. Build with
  `-DEDXN_TRACE` for the frames on stderr (OS-9 has no environment).

## Build

```sh
./platform/os9/build.sh            # → build-os9/edx (an OS-9 program module)
```

It needs the NavX SDK checkout next to this one (`../navx-sdk`, built),
and navx-firmware's `navxd/line.h` (`../navx-firmware`).
The interpreter state is about 108 KB, so the module gets a 192 KB stack.

## Run on the NavX emulator

```sh
navx run --steps 3000000000 --flash <dir with PRGs> build-os9/edx /smnand/IKE.prg INFO
```

The emulator's flash is `/smnand`. Large SGBDs (2–3 MB) need about
90 M instructions just to load, more than `navx run`'s default budget.

Checked against the POSIX build (2026-11-28):
- offline, INFO, IDENT and FS_LESEN give the same results on 60 real SGBDs;
- on a car's ECU (an E46 bench MS43, MS430DS0), IDENT, FS_LESEN and two
  STATUS jobs give the same results. That ran on the NavX emulator with
  its `/kline` wired to a pass-through K+DCAN cable, paced by the wall
  clock (`now` and `clock`): with emulated time a busy CPU runs ahead of
  the line, so timeouts expire early.

## Not yet

- On the unit itself (`--port /t1` with a Link Lite cable on X1312).
- KWP2000 at 10400: scspiluart has no baud code for it; no fast or
  5-baud init.
- Timing: `ticks` and the timers use the kernel's 10 ms tick.
