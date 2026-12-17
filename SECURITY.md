# Security policy

## Supported versions

Only the latest release and the `main` branch get fixes.

## Reporting a vulnerability

Please report security problems privately through GitHub's "Report a vulnerability" button on this repository's
Security tab (private vulnerability reporting). Do not open a public issue for them.

Include what is affected (part and version or commit), how to reproduce it, and what an attacker could do with it.
Do not attach game files, dumps, keys or other copyrighted material; describe the input instead.

You can expect an acknowledgement within a week. Once a fix is ready it is released and the report is credited
(unless you ask not to be named).

## Scope

nxglue reads files the user supplies (their own game dumps, mods, settings files). Memory-safety bugs in those
readers (the RomFS, NSO, archive, font and settings parsers, the mod loader) are in scope. Problems that need an
attacker to already run code as the user are not.
