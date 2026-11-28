# platform/os9

OS-9000/MIPS backend: ediabasx on the BMW MK4 navigation computer,
running NavX. It builds with the NavX SDK's `navx-cc` (clang, MIPS I,
soft float, position-independent OS-9 modules).

## What's here

- **`loaders.c`**: the SGBD and table loaders over OS-9 files. RBF names
  are case-insensitive, so there's no directory scan as in the POSIX
  loaders. The `_fn` pointers exist because the SDK's code can't take a
  function's address itself.
- **`serial.c`**: the K-line transport. It's a placeholder for now:
  creating one fails, so jobs run offline only (INFO, tables, anything
  without `xsend`).

## Build

```sh
./platform/os9/build.sh            # → build-os9/edx (an OS-9 program module)
```

It needs the NavX SDK checkout next to this one (`../navx-sdk`, built).
The interpreter state is about 108 KB, so the module gets a 192 KB stack.

## Run on the NavX emulator

```sh
navx run --steps 3000000000 --flash <dir with PRGs> build-os9/edx /smnand/IKE.prg INFO
```

The emulator's flash is `/smnand`. Large SGBDs (2–3 MB) need about
90 M instructions just to load, more than `navx run`'s default budget.

Checked against the POSIX build (2026-11-28): INFO, IDENT and FS_LESEN
(offline) give the same results on a spread of real SGBDs.

## Not yet

- The K-line on the unit's serial port (t1, 9600 8E1 for DS2, through
  a K-line cable on X1312).
- Timing: `ticks` and the timers use the kernel's 10 ms tick.
