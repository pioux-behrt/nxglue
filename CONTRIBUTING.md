# Contributing to nxglue

Thank you for helping. A few rules keep the project legally clean and the libraries stable.

## Pull requests

1. Fork the repository and branch from `main`. One topic per pull request; keep each commit buildable.
2. Run `make check` and `make test` (see README.md for `SDL3_PREFIX` / `DEPS`) before you open the pull request, and
   say in its description what you ran and on which OS, GPU and driver.
3. A change to a public header, an ABI number or a CONTRACTS file needs a maintainer's review of the contract first:
   open an issue describing the change before the pull request. Each part keeps its own CHANGELOG and CONTRACTS;
   update them in the same pull request.
4. A behaviour that is not right for every game goes behind a profile value or a device fact, not a game's name.

## Licence of contributions

nxglue is MIT (LICENSE). By opening a pull request you agree that your contribution is licensed under the MIT
licence of this repository, and you confirm that you have the right to submit it. Third-party code you add must be
under a compatible permissive licence, and it must be listed in the part's THIRD_PARTY.md with its licence text.

## What is not accepted

- Code from GPL-licensed projects (emulators or other), or code written while reading them. Describe the behaviour
  you need from public documentation, MIT-licensed sources or your own measurement instead.
- Leaked material of any kind: source code, symbol maps or names from leaks.
- Game code, game data, console firmware, keys, dumps, saves, or assets or shaders taken from games; tables of names
  or addresses taken from a game.
- Code whose licence is unknown.

## Reporting bugs

Open an issue with the part, version or commit, OS, GPU and driver, and a log. Never attach game files, keys or
dumps. Security problems: see SECURITY.md.
